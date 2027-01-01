"""数学视图 mathOps 清单对账（阶段 1 第 5 小步；docs/数学视图_plan.md）。

## 这条规则盯的是什么

`kdx/shaders/math_ops_schema.lua` 的 `mathOps` 段是 Slang 自由函数签名的**提取清单 +
交叉校验期望值**（真相源 = 编译指定 shader 的 import 闭包在 Slang 反射里的签名）；
`just reflect` 的 `reflection_tool mathops` 吃它并产出 `kdx/generated/math_ops.json`
（入库 + 进 SHA1 护栏）。构建期 SHA1 护栏（`cmake/ReflectionManifest.cmake`）只哈希
**输入** ⟹ 它看不见的两类正是本规则的射程（立论同 `rules_reflection`）：

1. **生成物被手改 / 改了 schema 没重跑 `just reflect`**：JSON 与 schema 逐字段对不上，
   而 SHA1 全绿 + 构建全绿；
2. **schema 锚漂**：`sourceAnchor` 号称「逐字存在于 sourceModule 的唯一片段」，源码改签名后
   没人回来改锚 ⟹ 清单里的签名与真源码脱节，而没有任何编译器看得见这件事。

## 三条对账面（与不覆盖面同等重要）

1. **schema ↔ JSON 逐字段**：同一组 ops 且顺序一致；逐条比
   `name / passState / sourceModule / entry / diff / adjointEntry / sourceAnchor /
   returnType`、`params`（逐参数 name/type/顺序 + JSON 侧 `out/inOut` 必须 false）、
   `boundaryOpIds`（数组逐项一致）；JSON 侧 `differentiable/noDiff` 必须存在且是 bool
   （值不参与 schema 对账——它们来自 Slang 反射修饰符，不是 schema 声明）。
2. **源码锚**：每条 op 的 `sourceModule` 文件可读；`sourceAnchor` 非空且在文件**原始文本**里
   恰好出现 1 次（0 次 = 锚漂，>1 次 = 锚不唯一）。按原文计数（不剥注释）——把签名抄进注释
   同样造成「锚不唯一」，那正是要求消歧的形态。
3. **schema 自身约束**（与 `tools/reflection_tool.cpp::validateMathOpsSchema` 同口径）：
   必填字段非空、`diff` 在合法词表内、`diff == manualAdjoint ⇔ adjointEntry 非空`、
   参数 name/type 非空、op `name` 不得重复。

**不覆盖面（明写）**：不重新跑 Slang 反射（`just reflect` 才是反射对账面，本规则是纯文本；
schema↔JSON 两侧可以一起陈旧）；不比 shader 里函数体数学表达式（那是梯度夹具/门的事）；
不校验 `passState` 词表是否存在（那是 `kdx/base/pass_vocabulary.cppm` 的编译期/测试面）。

## severity 口径（照 rules_reflection / rules_rpc 的两档）

- **对账不一致 = warning**：schema↔JSON 字段/顺序/参数/数组不一致、源码锚漂移或不唯一。
- **规则自身失效 = error**：schema/JSON 读不到、Lua/JSON 解析失败、`mathOps`/`ops` 非数组
  或扫出 0 条、`sourceModule` 读不到（该 op 的源码锚面空跑）、schema 自身约束违规
  （C++ 生成器会拒绝这份 schema，reflection_tool 已判 FAIL）、自检锚点失效。
  失效不出声时，「零警告」会被读成「清单与源码一致」。
两者都**不阻断构建**——只有 `--strict` 才随其它警告 exit 1。

## 正反锚自检（`_MATH_OPS_ANCHORS`，在检查函数开头跑）

合成输入（schema 文本 / JSON 文本 / 合成源码映射）直接喂 `_reconcile` 本体，不碰磁盘、
不写仓库文件。**第一条是阳性对照**（合法 schema + JSON + 合成源码 → 0 条），随后逐项变异：
删一条 op / 改参数 type / 改 diff / 改 sourceAnchor（源码不存在）/ 源码里锚出现两次 /
JSON 读不到 / JSON 解析失败 / ops 空 / 重复 name / JSON out 为 true / 缺 bool 字段 /
sourceModule 读不到 —— 必须报出对应问题且 severity 对得上。任一不符 = error
「mathOps 规则自检失效」。锚点表 = 本模块 `_MATH_OPS_ANCHORS`。

## 读数

模块级 `SCAN` 记 `{"ops", "源码锚", "字段对账"}`；`main.py` 每次构建打印
`[style-check] mathOps 清单: <N> 条 / 源码锚 <N> / 字段对账 <N>`。读数函数名
`math_ops_readout` 刻意不与既有 readout 重名（同名会被 main.py 后一条 import 静默顶掉，
实测踩过，见 `coverage_layers.py` 同名坑的注释）。扫描面 0 条时读数显式报「扫描面为空」，
不印成空白或 0/0。

## 固定梯度表 manifest 对账（docs/FSR纳入自身_规范.md §3.4；§29）

`kdx/upscale_grad_manifest.lua` 是 §3.4 固定梯度表的唯一真相源；`just reflect` 的
`reflection_tool render --lua` 吃它 + `tools/templates/upscale_grad_manifest_md.inja`
渲染生成视图 `kdx/generated/upscale_grad_manifest.md`（md 不进 KDX_GENERATED_CPPM；
shader glob 进 SHA1 护栏）。规范文档 §3.4 只保留口径叙述与指向生成视图的指针。
本规则（`upscale_grad_manifest_checks`）盯五个面：

1. **规则自身失效 = error**：manifest/生成 md/规范文档读不到，manifest Lua 解析失败或抛异常，
   根 `rows` 缺失/非数组/0 条，规范文档找不到 `### 3.4` 节，或自检锚点失效。失效不许静默绿。
2. **manifest 自洽**：每行必填字段（`id/pass/location/nonDiff/forwardPreserved/backwardProxy/
   reason/paramRequired`）非空字符串；`id` 唯一；`sourceAnchors` 非空数组且每项 `file/anchor`
   非空；单元格值不得含 `|`（会破坏 md 表）。
3. **源码锚**：每个 `sourceAnchors` 的 `file` 可读（仓库根相对），`anchor` 在文件原始文本中
   出现 ≥ 1 次；0 次 = 锚漂（warning，点名 id/file/anchor）；文件读不到 = error。
4. **生成 md ↔ manifest**：表头 7 列名 = 旧表口径、分隔行合法、数据行数 == manifest rows 数、
   逐行逐格 trim 后与 manifest 7 列逐字一致；开头含 Auto-generated / DO NOT EDIT 与 manifest
   指针。不一致 = warning（点名行/列）；文件缺失/表格结构缺失 = error。
5. **规范文档 §3.4**：截取 `### 3.4` 到下一 `##` 节；必须含生成物指针
   `kdx/generated/upscale_grad_manifest.md`，且节内不得再有 Markdown 表行（手工表 = warning，
   `--strict` 红）；标题丢失 = error。

severity：对账不一致/锚漂/文档漂 = warning（`--strict` 也红）；规则失效 + manifest 结构/
重复/空 = error。读数函数 `upscale_grad_readout`（不与既有 readout 重名），`main.py` 打印
`[style-check] 固定梯度 manifest: <rows> 行 / 源码锚 <N> / 视图 <N> 行`；扫描面 0 条显示
「**扫描面为空**（见上面的 ERROR）」。

正反锚自检（`_UPSCALE_GRAD_ANCHORS`，第一条阳性对照）用合成 manifest/md/文档/源码映射
直接喂 `_reconcile_upscale_grad` 本体；覆盖删行、改 md 一格、锚漂、源码文件缺失、§3.4 手工表、
§3.4 缺指针、manifest 空/解析失败/读不到、id 重复、单元格含 `|`、md/文档读不到/缺标题等，
任一不符 = error「固定梯度 manifest 规则自检失效」。不覆盖面：不重新渲染 md（`just reflect`
是产物对账面）；不校验 shader 函数体数学语义；行号只作 location 显示原文、不入判据。
"""

from __future__ import annotations

import copy
import json
import re
from collections.abc import Callable
from pathlib import Path

from config import (FSR_SPEC_MD, MATH_OPS_JSON, MATH_OPS_SCHEMA, ROOT,
                    UPSCALE_GRAD_MANIFEST, UPSCALE_GRAD_MANIFEST_MD)
from fs import read_text
from models import Warning
from rules_rpc import LuaParseError, parse_lua_table

# 最近一次执行的覆盖面读数（main.py 每次构建打印，让「跑过且覆盖面多大」看得见）
SCAN: dict[str, int] = {}

_PFX = "数学视图 mathOps 对账："
_FAIL_PFX = "数学视图 mathOps 对账失效："

# schema 侧逐字段对账面（JSON 侧同名键必须逐字相等）
_SCHEMA_FIELDS = ("name", "passState", "sourceModule", "entry", "diff", "adjointEntry",
                  "sourceAnchor", "returnType")
# 必填非空字段（validateMathOpsSchema 的 require 清单；diff 另按合法词表判）
_SCHEMA_REQUIRED = ("name", "passState", "sourceModule", "entry", "sourceAnchor",
                    "returnType")
_DIFF_VALUES = ("autoBwd", "manualAdjoint", "nonDiff")
# JSON 侧来自 Slang 反射的 bool 字段（值不参与 schema 对账，但必须存在且类型正确）
_JSON_BOOL_FIELDS = ("differentiable", "noDiff")


def _fail(rel: str, line: int, msg: str) -> Warning:
    """规则自身失效 = error 级（不是「一条不一致」，是「本规则没脸自称是绿的」）。"""
    return Warning(rel, line, _FAIL_PFX + msg, "error")


def _line_of(text: str | None, needle: str, start: int = 0) -> int:
    """needle 在 text 里首次出现（>= start）的 1-based 行号；找不到 = 0（文件级）。"""
    if not text or not needle:
        return 0
    idx = text.find(needle, start)
    if idx < 0:
        return 0
    return text.count("\n", 0, idx) + 1


def _type_name(value: object) -> str:
    return type(value).__name__


# ─── 面 3：schema 自身约束（同 reflection_tool.cpp::validateMathOpsSchema 口径）───────

def _schema_constraint_issues(ws: list[Warning], schema_rel: str, schema_ops: list,
                              schema_text: str) -> dict[str, int]:
    """逐条查 schema 约束 → {op 名: 行号}（行号供对账消息挂锚，另一侧位置写进正文）。"""
    lines: dict[str, int] = {}
    seen: set[str] = set()
    cursor = 0
    for i, op in enumerate(schema_ops):
        if not isinstance(op, dict):
            ws.append(_fail(schema_rel, 0,
                            f"mathOps[{i}] 不是命名表（解析不动；格式变了？）"))
            continue
        raw_name = op.get("name")
        name = raw_name if isinstance(raw_name, str) else ""
        needle = f'name = "{name}"' if name else ""
        pos = schema_text.find(needle, cursor) if needle else -1
        line = schema_text.count("\n", 0, pos) + 1 if pos >= 0 else 0
        if pos >= 0:
            cursor = pos + 1
        where = f"mathOps[{i}] '{name}'"
        for field in _SCHEMA_REQUIRED:
            val = op.get(field)
            if not isinstance(val, str) or not val:
                ws.append(_fail(schema_rel, line,
                                f"{where}: 必填字段 '{field}' 为空或非字符串"
                                "（validateMathOpsSchema 会拒绝）"))
        diff = op.get("diff") if isinstance(op.get("diff"), str) else ""
        adj = op.get("adjointEntry") if isinstance(op.get("adjointEntry"), str) else ""
        if diff and diff not in _DIFF_VALUES:
            ws.append(_fail(schema_rel, line,
                            f"{where}: diff='{diff}' 非法（合法值："
                            + " / ".join(_DIFF_VALUES) + "）"))
        if diff == "manualAdjoint" and not adj:
            ws.append(_fail(schema_rel, line, f"{where}: diff=manualAdjoint 但 adjointEntry 为空"))
        if diff != "manualAdjoint" and adj:
            ws.append(_fail(schema_rel, line,
                            f"{where}: diff='{diff}' 但 adjointEntry='{adj}' 非空"
                            "（只有 manualAdjoint 可填）"))
        params = op.get("params")
        if params is not None and not isinstance(params, list):
            ws.append(_fail(schema_rel, line,
                            f"{where}: params 不是数组（实际 {_type_name(params)}）"))
        elif isinstance(params, list):
            for pi, p in enumerate(params):
                if not isinstance(p, dict):
                    ws.append(_fail(schema_rel, line, f"{where} params[{pi}] 不是命名表"))
                    continue
                for pf in ("name", "type"):
                    pv = p.get(pf)
                    if not isinstance(pv, str) or not pv:
                        ws.append(_fail(schema_rel, line,
                                        f"{where} params[{pi}]: '{pf}' 为空或非字符串"))
        if name:
            if name in seen:
                ws.append(_fail(schema_rel, line, f"{where}: name 重复（schema 内必须唯一）"))
            else:
                seen.add(name)
                lines[name] = line
    return lines


# ─── 面 1：schema ↔ JSON 逐字段 / 顺序 / 参数 / 数组 ─────────────────────────────

def _compare_params(ws: list[Warning], json_rel: str, jline: int, op_name: str,
                    sp: object, jp: object, counts: dict[str, int]) -> None:
    counts["字段对账"] += 1
    if not isinstance(sp, list) or not isinstance(jp, list):
        ws.append(Warning(json_rel, jline,
                          _PFX + f"op '{op_name}' 的 params 不是数组"
                          f"（schema 侧 {_type_name(sp)} / JSON 侧 {_type_name(jp)}）",
                          "warning"))
        return
    if len(sp) != len(jp):
        ws.append(Warning(json_rel, jline,
                          _PFX + f"op '{op_name}' 的 params 条数不一致："
                          f"schema {len(sp)}，JSON {len(jp)}", "warning"))
    for pi in range(min(len(sp), len(jp))):
        counts["字段对账"] += 1
        s_param = sp[pi] if isinstance(sp[pi], dict) else {}
        j_param = jp[pi]
        if not isinstance(j_param, dict):
            ws.append(Warning(json_rel, jline,
                              _PFX + f"op '{op_name}' 的 params[{pi}] 不是对象"
                              f"（实际 {_type_name(j_param)}）", "warning"))
            continue
        for pf in ("name", "type"):
            sv = s_param.get(pf, "")
            jv = j_param.get(pf)
            if not isinstance(jv, str) or sv != jv:
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{op_name}' 的 params[{pi}].{pf} 不一致："
                                  f"schema {sv!r}，JSON {jv!r}", "warning"))
        for flag in ("out", "inOut"):
            v = j_param.get(flag)
            if v is not False:
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{op_name}' 的 params[{pi}].{flag} 必须为 false"
                                  f"（mathOps 只收纯值参数；实际 {v!r}）", "warning"))


def _compare_ops(ws: list[Warning], schema_ops: list, json_ops: list,
                 schema_lines: dict[str, int], schema_rel: str, json_rel: str,
                 json_text: str, counts: dict[str, int]) -> None:
    """面 1 本体：schema 逐条期望 ↔ JSON 逐条产物。"""
    json_by_name: dict[str, tuple[dict, int]] = {}
    for op in json_ops:
        nm = op.get("name")
        if not isinstance(nm, str) or not nm:
            ws.append(Warning(json_rel, 0,
                              _PFX + "JSON ops 里有条目的 name 缺失或不是非空字符串",
                              "warning"))
            continue
        jline = _line_of(json_text, f'"name": "{nm}"')
        if nm in json_by_name:
            ws.append(_fail(json_rel, jline,
                            f"JSON ops 里 name '{nm}' 重复（生成物被手改？）"))
            continue
        json_by_name[nm] = (op, jline)

    schema_names = [op.get("name") if isinstance(op.get("name"), str) else ""
                    for op in schema_ops if isinstance(op, dict)]
    json_names = [op.get("name") if isinstance(op.get("name"), str) else ""
                  for op in json_ops]
    if schema_names != json_names:
        ws.append(Warning(json_rel, 0,
                          _PFX + f"ops 构成/顺序不一致：schema = {schema_names}，"
                          f"JSON = {json_names}（改了 schema 没重跑 just reflect？"
                          "或生成物被手改）", "warning"))

    for op in schema_ops:
        if not isinstance(op, dict):
            continue
        name = op.get("name")
        if not isinstance(name, str) or not name:
            continue
        hit = json_by_name.get(name)
        if hit is None:
            continue  # 构成不一致已点名，不把同一件事报两遍
        jop, jline = hit
        sline = schema_lines.get(name, 0)
        for field in _SCHEMA_FIELDS:
            counts["字段对账"] += 1
            if field not in jop:
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{name}' 的 JSON 条目缺字段 '{field}'"
                                  "（生成物被手改？或没重跑 just reflect）", "warning"))
                continue
            sv = op.get(field, "")
            jv = jop.get(field)
            if not isinstance(jv, str):
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{name}' 的字段 '{field}' 不是字符串"
                                  f"（实际 {_type_name(jv)}）", "warning"))
                continue
            if not isinstance(sv, str):
                sv = str(sv)
            if sv != jv:
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{name}' 的字段 '{field}' 不一致："
                                  f"schema {schema_rel}:{sline} 是 {sv!r}，JSON 是 {jv!r}"
                                  "（生成物是产物：改 schema 后 just reflect，别手改）",
                                  "warning"))
        for bfield in _JSON_BOOL_FIELDS:
            counts["字段对账"] += 1
            v = jop.get(bfield)
            if not isinstance(v, bool):
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{name}' 的 '{bfield}' 必须存在且是 bool"
                                  f"（实际 {v!r}）", "warning"))
        _compare_params(ws, json_rel, jline, name, op.get("params"),
                        jop.get("params"), counts)
        counts["字段对账"] += 1
        sb = op.get("boundaryOpIds", [])
        sb = sb if isinstance(sb, list) else []
        jb = jop.get("boundaryOpIds")
        if not isinstance(jb, list) or [str(x) for x in sb] != jb:
            ws.append(Warning(json_rel, jline,
                              _PFX + f"op '{name}' 的 boundaryOpIds 不一致："
                              f"schema {sb!r}，JSON {jb!r}", "warning"))


# ─── 面 2：源码锚（sourceModule 可读 + sourceAnchor 恰好出现 1 次）─────────────────

def _anchor_issues(ws: list[Warning], schema_ops: list,
                   load_source: Callable[[str], str | None],
                   counts: dict[str, int]) -> None:
    for op in schema_ops:
        if not isinstance(op, dict):
            continue
        name = op.get("name") if isinstance(op.get("name"), str) else ""
        module = op.get("sourceModule") if isinstance(op.get("sourceModule"), str) else ""
        anchor = op.get("sourceAnchor") if isinstance(op.get("sourceAnchor"), str) else ""
        if not module or not anchor:
            continue  # 空值已由 schema 约束报 error，不重复报一次误导性锚漂
        src = load_source(module)
        if src is None:
            ws.append(_fail(module, 0,
                            f"op '{name}' 的 sourceModule '{module}' 读不到（不存在/改名/"
                            "搬走？）——这条 op 的源码锚面空跑"))
            continue
        n = src.count(anchor)
        if n == 1:
            counts["源码锚"] += 1
        elif n == 0:
            ws.append(Warning(module, 0,
                              _PFX + f"op '{name}' 的 sourceAnchor 在 {module} 里出现 0 次"
                              f"（锚漂：函数签名改了/文件搬了？锚必须逐字存在）："
                              f"{anchor!r}", "warning"))
        else:
            line = _line_of(src, anchor)
            ws.append(Warning(module, line,
                              _PFX + f"op '{name}' 的 sourceAnchor 在 {module} 里出现 {n} 次"
                              f"（锚必须唯一，不唯一 = 对账无判别力）：{anchor!r}",
                              "warning"))


# ─── 核心对账（纯函数：文本进、Warning 出；可被合成输入注入）───────────────────────

def _reconcile(schema_text: str | None, json_text: str | None,
               load_source: Callable[[str], str | None],
               schema_rel: str = MATH_OPS_SCHEMA,
               json_rel: str = MATH_OPS_JSON) -> tuple[list[Warning], dict[str, int]]:
    """三面全跑。`None` = 读不到（失效路径必须出声，不许静默绿）。

    `load_source(rel) -> 文本 | None` 是源码面唯一的读盘入口：真实运行传 `read_text` 包装，
    自检锚点传合成 dict（不碰磁盘）。
    """
    ws: list[Warning] = []
    counts = {"ops": 0, "源码锚": 0, "字段对账": 0}

    # ── schema 侧：读不到 / 解析失败 / 段形态不符 / 0 条 一律 error 并早退 ──
    if schema_text is None:
        return [_fail(schema_rel, 0, f"读不到 schema 文件（{schema_rel}）——本次未做任何对账")], counts
    try:
        root = parse_lua_table(schema_text)
    except LuaParseError as exc:
        return [_fail(schema_rel, 0,
                      f"{schema_rel} Lua 解析失败：{exc}——本次未做任何对账")], counts
    except Exception as exc:  # noqa: BLE001 —— 解析器自身崩（实测：EOF 停在 `key =` 时
        # rules_rpc._parse_table 抛 IndexError 而非 LuaParseError）也必须「失效出声」，
        # 不许把 style-check 进程崩掉（uncaught 异常 exit 1 会被 ninja 误判成检查失败）。
        return [_fail(schema_rel, 0,
                      f"{schema_rel} Lua 解析异常（{type(exc).__name__}: {exc}）"
                      "——本次未做任何对账")], counts
    if not isinstance(root, dict) or "mathOps" not in root:
        return [_fail(schema_rel, 0,
                      f"{schema_rel} 里没有 mathOps 段（键名改了/被删？）"
                      "——本次未做任何对账")], counts
    schema_ops = root["mathOps"]
    if not isinstance(schema_ops, list):
        return [_fail(schema_rel, 0,
                      f"{schema_rel} 的 mathOps 不是数组（实际 {_type_name(schema_ops)}）"
                      "——本次未做任何对账")], counts
    if not schema_ops:
        return [_fail(schema_rel, 0,
                      f"{schema_rel} 的 mathOps 解析出 0 条（扫描面为空）"
                      "——本次未做任何对账")], counts
    counts["ops"] = len(schema_ops)

    schema_lines = _schema_constraint_issues(ws, schema_rel, schema_ops, schema_text)

    # ── JSON 侧：读不到 / 解析失败 / 形态不符 / 0 条 一律 error（不早退：schema 约束与
    #    源码锚两面照跑，只跳过跨侧对账，避免造假级联噪声）──
    json_ops: list = []
    json_ok = True
    if json_text is None:
        ws.append(_fail(json_rel, 0, f"读不到生成物（{json_rel}）——本次未做任何对账"))
        json_ok = False
    else:
        try:
            jroot = json.loads(json_text)
        except ValueError as exc:
            ws.append(_fail(json_rel, 0, f"{json_rel} JSON 解析失败：{exc}——本次未做任何对账"))
            json_ok = False
        else:
            if not isinstance(jroot, dict) or "ops" not in jroot:
                ws.append(_fail(json_rel, 0,
                                f"{json_rel} 里没有 ops 数组（格式不符）——本次未做任何对账"))
                json_ok = False
            elif not isinstance(jroot["ops"], list):
                ws.append(_fail(json_rel, 0,
                                f"{json_rel} 的 ops 不是数组（实际 {_type_name(jroot['ops'])}）"
                                "——本次未做任何对账"))
                json_ok = False
            elif not jroot["ops"]:
                ws.append(_fail(json_rel, 0,
                                f"{json_rel} 的 ops 解析出 0 条（扫描面为空）"
                                "——本次未做任何对账"))
                json_ok = False
            else:
                bad = [i for i, e in enumerate(jroot["ops"]) if not isinstance(e, dict)]
                if bad:
                    ws.append(_fail(json_rel, 0,
                                    f"{json_rel} 的 ops 里第 {bad[:3]} 条不是对象"
                                    "（格式不符）——本次未做跨侧对账"))
                    json_ok = False
                else:
                    json_ops = jroot["ops"]

    if json_ok:
        _compare_ops(ws, schema_ops, json_ops, schema_lines, schema_rel, json_rel,
                     json_text or "", counts)
    _anchor_issues(ws, schema_ops, load_source, counts)
    return ws, counts


# ─── 正反锚自检（第一条必须是阳性对照；合成输入直接喂 `_reconcile` 本体）────────────

_ANCHOR_SCHEMA_REL = "kdx/shaders/probe_math_schema.lua"
_ANCHOR_JSON_REL = "kdx/generated/probe_math_ops.json"
_ANCHOR_MODULE = "kdx/shaders/probe_math.slang"
_ANCHOR_SOURCE = (
    "float probeAdd(float a, float b)\n"
    "{\n"
    "    return a + b;\n"
    "}\n"
    "\n"
    "float probeMulScale(float x, float s)\n"
    "{\n"
    "    return x * s;\n"
    "}\n"
)

_ANCHOR_SCHEMA = """return {
    mathOps = {
        {
            name = "probeAdd",
            passState = "upscale_prepare_inputs",
            sourceModule = "kdx/shaders/probe_math.slang",
            entry = "probeAdd",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float probeAdd(float a, float b)",
            returnType = "float",
            params = {
                { name = "a", type = "float" },
                { name = "b", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "probeMulScale",
            passState = "upscale_prepare_inputs",
            sourceModule = "kdx/shaders/probe_math.slang",
            entry = "probeMulScale",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float probeMulScale(float x, float s)",
            returnType = "float",
            params = {
                { name = "x", type = "float" },
                { name = "s", type = "float" },
            },
            boundaryOpIds = { "probeBoundary" },
        },
    },
}
"""

_ANCHOR_JSON_OPS: list[dict] = [
    {
        "name": "probeAdd",
        "passState": "upscale_prepare_inputs",
        "sourceModule": "kdx/shaders/probe_math.slang",
        "entry": "probeAdd",
        "diff": "autoBwd",
        "adjointEntry": "",
        "sourceAnchor": "float probeAdd(float a, float b)",
        "returnType": "float",
        "differentiable": True,
        "noDiff": False,
        "params": [
            {"name": "a", "type": "float", "out": False, "inOut": False},
            {"name": "b", "type": "float", "out": False, "inOut": False},
        ],
        "boundaryOpIds": [],
    },
    {
        "name": "probeMulScale",
        "passState": "upscale_prepare_inputs",
        "sourceModule": "kdx/shaders/probe_math.slang",
        "entry": "probeMulScale",
        "diff": "autoBwd",
        "adjointEntry": "",
        "sourceAnchor": "float probeMulScale(float x, float s)",
        "returnType": "float",
        "differentiable": True,
        "noDiff": False,
        "params": [
            {"name": "x", "type": "float", "out": False, "inOut": False},
            {"name": "s", "type": "float", "out": False, "inOut": False},
        ],
        "boundaryOpIds": ["probeBoundary"],
    },
]


def _ops(*mutators) -> list[dict]:
    """基线的深拷贝 + 逐条变异（`mut(ops)`），让锚点用例读起来是「改了什么」。"""
    ops = copy.deepcopy(_ANCHOR_JSON_OPS)
    for fn in mutators:
        fn(ops)
    return ops


def _jtext(ops: list[dict]) -> str:
    return json.dumps({"note": "synthetic", "ops": ops}, ensure_ascii=False, indent=2)


_MUT_PARAM_TYPE = _ops(lambda o: o[0]["params"][0].__setitem__("type", "glm::vec4"))
_MUT_DIFF = _ops(lambda o: o[0].__setitem__("diff", "nonDiff"))
_MUT_OUT_TRUE = _ops(lambda o: o[0]["params"][0].__setitem__("out", True))
_MUT_BAD_BOOL = _ops(lambda o: o[1].pop("noDiff"))
_MUT_BOUNDARY = _ops(lambda o: o[1].__setitem__("boundaryOpIds", []))

_SOURCES_OK = {_ANCHOR_MODULE: _ANCHOR_SOURCE}
_SOURCE_DOUBLED = _ANCHOR_SOURCE + "\n" + _ANCHOR_SOURCE

# 每条 = (名字, schema 文本, JSON 文本（None = 读不到）, 源码映射, 期望 [(消息子串, severity)])。
# 期望为空 = 阳性对照（必须 0 条）。🔴 第一条必须是阳性对照：它不过 = 锚点把正常输入也判错，
# 后面那些「报出来了」的断言就没有意义（同 md_table_checks / rules_text 的 RT 豁免锚）。
_MATH_OPS_ANCHORS: tuple[tuple[str, str | None, str | None, dict[str, str | None],
                              tuple[tuple[str, str], ...]], ...] = (
    ("阳性对照：合法 schema + JSON + 合成源码 → 0 条",
     _ANCHOR_SCHEMA, _jtext(_ops()), _SOURCES_OK, ()),
    ("JSON 删一条 op → 报 ops 构成/顺序不一致（warning）",
     _ANCHOR_SCHEMA, _jtext(_ops(lambda o: o.pop(1))), _SOURCES_OK,
     (("ops 构成/顺序不一致", "warning"),)),
    ("JSON 改参数 type → 报 params 不一致并点名 op（warning）",
     _ANCHOR_SCHEMA, _jtext(_MUT_PARAM_TYPE), _SOURCES_OK,
     (("params[0].type 不一致", "warning"), ("probeAdd", "warning"))),
    ("JSON 改 diff → 报字段 diff 不一致（warning）",
     _ANCHOR_SCHEMA, _jtext(_MUT_DIFF), _SOURCES_OK,
     (("字段 'diff' 不一致", "warning"),)),
    ("schema 改 sourceAnchor 成源码里不存在的值 → 报锚漂 0 次（warning）",
     _ANCHOR_SCHEMA.replace("float probeAdd(float a, float b)",
                            "float probeAdd(float a, float b, float c)"),
     _jtext(_ops()), _SOURCES_OK,
     (("sourceAnchor", "warning"), ("出现 0 次", "warning"))),
    ("源码里锚出现两次 → 报锚不唯一（warning）",
     _ANCHOR_SCHEMA, _jtext(_ops()), {_ANCHOR_MODULE: _SOURCE_DOUBLED},
     (("出现 2 次", "warning"), ("锚必须唯一", "warning"))),
    ("JSON 读不到 → 报失效（error），不静默全绿",
     _ANCHOR_SCHEMA, None, _SOURCES_OK,
     (("读不到生成物", "error"),)),
    ("JSON 解析失败 → 报失效（error）",
     _ANCHOR_SCHEMA, "{ not json", _SOURCES_OK,
     (("JSON 解析失败", "error"),)),
    ("schema ops 为空（扫描面 0 条）→ 报失效（error）",
     "return {\n    mathOps = {},\n}\n", _jtext(_ops()), _SOURCES_OK,
     (("解析出 0 条", "error"), ("扫描面为空", "error"))),
    ("schema mathOps 非数组 → 报失效（error）",
     'return {\n    mathOps = "oops",\n}\n', _jtext(_ops()), _SOURCES_OK,
     (("不是数组", "error"),)),
    ("schema 缺 `return {` → 报失效（error）",
     "mathOps = { }", _jtext(_ops()), _SOURCES_OK,
     (("Lua 解析失败", "error"),)),
    ("schema 在 `key =` 处截断（解析器抛 IndexError）→ 仍报失效（error，不崩进程）",
     "return { mathOps = { { name = ", _jtext(_ops()), _SOURCES_OK,
     (("Lua 解析异常", "error"),)),
    ("JSON ops 非数组 → 报失效（error）",
     _ANCHOR_SCHEMA, '{"ops": "oops"}', _SOURCES_OK,
     (("不是数组", "error"),)),
    ("schema 重复 name → 报 schema 约束违规（error）",
     _ANCHOR_SCHEMA.replace('name = "probeMulScale"', 'name = "probeAdd"'),
     _jtext(_ops()), _SOURCES_OK,
     (("name 重复", "error"),)),
    ("JSON out=true → 报 out/inOut 必须 false（warning）",
     _ANCHOR_SCHEMA, _jtext(_MUT_OUT_TRUE), _SOURCES_OK,
     (("out 必须为 false", "warning"),)),
    ("JSON 缺 noDiff（非 bool）→ 报 bool 字段缺失（warning）",
     _ANCHOR_SCHEMA, _jtext(_MUT_BAD_BOOL), _SOURCES_OK,
     (("'noDiff' 必须存在且是 bool", "warning"),)),
    ("JSON boundaryOpIds 不一致 → 报（warning）",
     _ANCHOR_SCHEMA, _jtext(_MUT_BOUNDARY), _SOURCES_OK,
     (("boundaryOpIds 不一致", "warning"),)),
    ("sourceModule 读不到 → 报失效（error，该 op 锚面空跑）",
     _ANCHOR_SCHEMA, _jtext(_ops()), {},
     (("sourceModule", "error"), ("读不到", "error"))),
)


def _anchor_fail(name: str, why: str) -> Warning:
    return Warning("tools/checks/rules_math_view.py", 0,
                   f"mathOps 规则自检失效：「{name}」{why}", "error")


def _math_ops_anchor_self_check() -> list[Warning]:
    """正反锚自检（在规则开头跑）：合成输入喂 `_reconcile` 本体，失败 = 规则自身坏了。"""
    out: list[Warning] = []
    for name, schema_text, json_text, sources, want in _MATH_OPS_ANCHORS:
        found, _counts = _reconcile(schema_text, json_text, sources.get,
                                    schema_rel=_ANCHOR_SCHEMA_REL,
                                    json_rel=_ANCHOR_JSON_REL)
        if not want:
            if found:
                detail = "；".join(f"[{w.severity}] {w.msg}" for w in found[:3])
                out.append(_anchor_fail(name,
                    f"是阳性对照，期望 0 条，实得 {len(found)} 条：{detail}"))
            continue
        for sub, sev in want:
            if not any(sub in w.msg and w.severity == sev for w in found):
                detail = ("；".join(f"[{w.severity}] {w.msg}" for w in found) or "0 条")
                out.append(_anchor_fail(name,
                    f"期望报出 {sev} 级且含 {sub!r} 的条目，实得：{detail}"))
    return out


# ─── 主规则与读数 ────────────────────────────────────────────────────────────

def math_ops_manifest_checks() -> list[Warning]:
    """数学视图 mathOps 清单对账。判据、覆盖面与不覆盖面见模块 docstring。"""
    ws = _math_ops_anchor_self_check()
    SCAN.clear()
    cache: dict[str, str | None] = {}

    def load_source(rel: str) -> str | None:
        if rel not in cache:
            cache[rel] = read_text(Path(ROOT) / rel)
        return cache[rel]

    found, counts = _reconcile(read_text(Path(ROOT) / MATH_OPS_SCHEMA),
                               read_text(Path(ROOT) / MATH_OPS_JSON),
                               load_source)
    SCAN.update(counts)
    ws.extend(found)
    return ws


def math_ops_readout() -> str:
    """最近一次执行的覆盖面读数；空串 = 规则没跑到（main.py 据此报「本次未执行」）。

    🔴 名字刻意不叫 `scan_readout`（与 rules_reflection 同名会被 main.py 的后一条 import
    静默顶掉——实测踩过，见 coverage_layers.py `coverage_readout` 的注释）。
    """
    if not SCAN:
        return ""
    if SCAN.get("ops", 0) == 0:
        return "**扫描面为空**（schema 0 条 ops，见上面的 ERROR）"
    return (f"{SCAN.get('ops', 0)} 条 / 源码锚 {SCAN.get('源码锚', 0)}"
            f" / 字段对账 {SCAN.get('字段对账', 0)}")


# ═══════════════════════════════════════════════════════════════════════════════
# 固定梯度表 manifest 对账（docs/FSR纳入自身_规范.md §3.4；docs/风格检查规则.md §29）
# ═══════════════════════════════════════════════════════════════════════════════

# 最近一次执行的覆盖面读数（与 mathOps 的 SCAN 分开，避免两条规则互相覆盖）
GRAD_SCAN: dict[str, int] = {}

_GRAD_PFX = "固定梯度 manifest 对账："
_GRAD_FAIL_PFX = "固定梯度 manifest 对账失效："

# 渲染表 7 列字段（顺序 = 表列序）与旧表表头原文（首列 cap pass → `pass`）
_GRAD_FIELDS = ("pass", "location", "nonDiff", "forwardPreserved", "backwardProxy",
                "reason", "paramRequired")
_GRAD_HEADER = ("pass", "位置（file:line / 函数）", "非可导点", "前向保持", "反向代理",
                "理由", "首期参数必经")
_GRAD_REQUIRED = ("id",) + _GRAD_FIELDS
_GRAD_SEP_RX = re.compile(r"^:?-{3,}:?$")


def _grad_fail(rel: str, line: int, msg: str) -> Warning:
    """规则自身失效 / manifest 结构违规 = error（不许静默绿）。"""
    return Warning(rel, line, _GRAD_FAIL_PFX + msg, "error")


def _md_cells(line: str) -> list[str]:
    """`| a | b |` → [a, b]（逐格 trim；不做转义处理——单元格内容本身不得含 `|`）。"""
    body = line.strip()
    if body.startswith("|"):
        body = body[1:]
    if body.endswith("|"):
        body = body[:-1]
    return [c.strip() for c in body.split("|")]


def _doc_section(lines: list[str], prefix: str) -> tuple[int, int] | None:
    """找 `### 3.4 ...` 到下一个 `## ` 节（如 `## 4`）之间的行区间 [start, end)。"""
    start = next((i for i, l in enumerate(lines) if l.startswith(prefix)), None)
    if start is None:
        return None
    end = len(lines)
    for j in range(start + 1, len(lines)):
        if re.match(r"^##\s+4(?:\s|$|[.、])", lines[j]) or lines[j].startswith("## "):
            end = j
            break
    return start, end


# ─── 核心对账（纯函数：文本进、Warning 出；可被合成输入注入）───────────────────────

def _reconcile_upscale_grad(
        manifest_text: str | None, md_text: str | None, doc_text: str | None,
        load_source: Callable[[str], str | None],
        manifest_rel: str = UPSCALE_GRAD_MANIFEST,
        md_rel: str = UPSCALE_GRAD_MANIFEST_MD,
        doc_rel: str = FSR_SPEC_MD) -> tuple[list[Warning], dict[str, int]]:
    """五面全跑。`None` = 读不到（失效路径必须出声，不许静默绿）。"""
    ws: list[Warning] = []
    counts = {"rows": 0, "源码锚": 0, "视图行": 0}

    # ── 1. manifest：读不到 / 解析失败 / 根形态不符 / 0 条 → error 并早退 ──
    if manifest_text is None:
        return [_grad_fail(manifest_rel, 0,
                           f"读不到固定梯度 manifest（{manifest_rel}）——本次未做任何对账")], counts
    try:
        root = parse_lua_table(manifest_text)
    except LuaParseError as exc:
        return [_grad_fail(manifest_rel, 0,
                           f"{manifest_rel} Lua 解析失败：{exc}——本次未做任何对账")], counts
    except Exception as exc:  # noqa: BLE001 —— 解析器自身崩也必须失效出声（同 mathOps）
        return [_grad_fail(manifest_rel, 0,
                           f"{manifest_rel} Lua 解析异常（{type(exc).__name__}: {exc}）"
                           "——本次未做任何对账")], counts
    if not isinstance(root, dict) or "rows" not in root:
        return [_grad_fail(manifest_rel, 0,
                           f"{manifest_rel} 里没有 rows 段（键名改了/被删？）"
                           "——本次未做任何对账")], counts
    rows = root["rows"]
    if not isinstance(rows, list):
        return [_grad_fail(manifest_rel, 0,
                           f"{manifest_rel} 的 rows 不是数组（实际 {_type_name(rows)}）"
                           "——本次未做任何对账")], counts
    if not rows:
        return [_grad_fail(manifest_rel, 0,
                           f"{manifest_rel} 的 rows 解析出 0 条（扫描面为空）"
                           "——本次未做任何对账")], counts
    counts["rows"] = len(rows)

    # ── 2. manifest 自洽 ──
    seen_ids: set[str] = set()
    for i, row in enumerate(rows):
        if not isinstance(row, dict):
            ws.append(_grad_fail(manifest_rel, 0,
                                 f"rows[{i}] 不是命名表（解析不动；格式变了？）"))
            continue
        raw_id = row.get("id")
        rid = raw_id if isinstance(raw_id, str) else ""
        line = _line_of(manifest_text, f'id = "{rid}"') if rid else 0
        where = f"rows[{i}] '{rid}'"
        for field in _GRAD_REQUIRED:
            val = row.get(field)
            if not isinstance(val, str) or not val:
                ws.append(_grad_fail(manifest_rel, line,
                                     f"{where}: 必填字段 '{field}' 为空或非字符串"))
        for field in _GRAD_FIELDS:
            val = row.get(field)
            if isinstance(val, str) and "|" in val:
                ws.append(_grad_fail(manifest_rel, line,
                                     f"{where}: 字段 '{field}' 含 '|'（会破坏 md 表）"))
        if rid:
            if rid in seen_ids:
                ws.append(_grad_fail(manifest_rel, line,
                                     f"{where}: id 重复（manifest 内必须唯一）"))
            else:
                seen_ids.add(rid)
        anchors = row.get("sourceAnchors")
        if not isinstance(anchors, list) or not anchors:
            ws.append(_grad_fail(manifest_rel, line,
                                 f"{where}: sourceAnchors 为空或非数组（至少 1 项）"))
            continue
        for ai, item in enumerate(anchors):
            if not isinstance(item, dict):
                ws.append(_grad_fail(manifest_rel, line,
                                     f"{where}: sourceAnchors[{ai}] 不是命名表"))
                continue
            for afield in ("file", "anchor"):
                av = item.get(afield)
                if not isinstance(av, str) or not av:
                    ws.append(_grad_fail(manifest_rel, line,
                                         f"{where}: sourceAnchors[{ai}] 的 '{afield}' 为空或非字符串"))

    # ── 3. 源码锚：file 可读 + anchor 出现 >= 1 次 ──
    for row in rows:
        if not isinstance(row, dict):
            continue
        rid = row.get("id") if isinstance(row.get("id"), str) else ""
        anchors = row.get("sourceAnchors")
        if not isinstance(anchors, list):
            continue
        for item in anchors:
            if not isinstance(item, dict):
                continue
            f = item.get("file") if isinstance(item.get("file"), str) else ""
            anc = item.get("anchor") if isinstance(item.get("anchor"), str) else ""
            if not f or not anc:
                continue  # 空值已由 manifest 自洽报 error，不重复报误导性锚漂
            src = load_source(f)
            if src is None:
                ws.append(_grad_fail(f, 0,
                                     f"row '{rid}': sourceAnchor 文件 '{f}' 读不到（该行锚面空跑）"))
                continue
            n = src.count(anc)
            if n >= 1:
                counts["源码锚"] += 1
            else:
                ws.append(Warning(f, 0,
                                  _GRAD_PFX + f"row '{rid}': sourceAnchor 在 {f} 里出现 0 次"
                                  f"（锚漂：源码改了/锚写错？必须逐字存在）：{anc!r}", "warning"))

    # ── 4. 生成 md ↔ manifest ──
    if md_text is None:
        ws.append(_grad_fail(md_rel, 0, f"读不到生成 md（{md_rel}）——md 对账面空跑"))
    else:
        head = "\n".join(md_text.splitlines()[:10])
        if "Auto-generated" not in head:
            ws.append(Warning(md_rel, 0, _GRAD_PFX + "生成 md 开头缺 Auto-generated 标记（被手改？）",
                              "warning"))
        if "DO NOT EDIT" not in head:
            ws.append(Warning(md_rel, 0, _GRAD_PFX + "生成 md 开头缺 DO NOT EDIT 标记（被手改？）",
                              "warning"))
        if manifest_rel not in head:
            ws.append(Warning(md_rel, 0,
                              _GRAD_PFX + f"生成 md 开头缺 manifest 指针（{manifest_rel}）", "warning"))
        md_lines = md_text.splitlines()
        pipe_lines = [(idx, l) for idx, l in enumerate(md_lines) if l.strip().startswith("|")]
        if len(pipe_lines) < 2:
            ws.append(_grad_fail(md_rel, 0,
                                 "生成 md 里找不到 Markdown 表格（至少表头+分隔行）"))
        else:
            h_idx, h_line = pipe_lines[0]
            header_cells = _md_cells(h_line)
            if tuple(header_cells) != _GRAD_HEADER:
                ws.append(Warning(md_rel, h_idx + 1,
                                  _GRAD_PFX + f"生成 md 表头与旧表不一致：期望 {_GRAD_HEADER!r}，"
                                  f"实际 {tuple(header_cells)!r}", "warning"))
            s_idx, s_line = pipe_lines[1]
            sep_cells = _md_cells(s_line)
            if len(sep_cells) != len(_GRAD_HEADER) or any(
                    not _GRAD_SEP_RX.match(c) for c in sep_cells):
                ws.append(_grad_fail(md_rel, s_idx + 1,
                                     "生成 md 分隔行缺失或形态不符（期望 7 列 `|---|…|`）"))
            data_lines = pipe_lines[2:]
            counts["视图行"] = len(data_lines)
            if len(data_lines) != len(rows):
                ws.append(Warning(md_rel, 0,
                                  _GRAD_PFX + f"生成 md 数据行数 {len(data_lines)} != "
                                  f"manifest rows 数 {len(rows)}（改了 manifest 没 just reflect？"
                                  "或生成物被手改）", "warning"))
            for i in range(min(len(data_lines), len(rows))):
                d_idx, d_line = data_lines[i]
                cells = _md_cells(d_line)
                row = rows[i] if isinstance(rows[i], dict) else {}
                rid = row.get("id") if isinstance(row.get("id"), str) else ""
                if len(cells) != len(_GRAD_FIELDS):
                    ws.append(Warning(md_rel, d_idx + 1,
                                      _GRAD_PFX + f"生成 md 第 {i + 1} 条数据行列数 != 7"
                                      f"（实际 {len(cells)}）", "warning"))
                    continue
                for ci, field in enumerate(_GRAD_FIELDS):
                    mv = row.get(field) if isinstance(row.get(field), str) else ""
                    mdv = cells[ci].strip()
                    if mv != mdv:
                        ws.append(Warning(md_rel, d_idx + 1,
                                          _GRAD_PFX + f"第 {i + 1} 行 '{rid}' 列 '{field}' "
                                          f"不一致：manifest {mv!r}，生成 md {mdv!r}"
                                          "（改 manifest 后 just reflect，别手改生成物）",
                                          "warning"))

    # ── 5. 规范文档 §3.4：指针 + 无手工表行 + 节标题存在 ──
    if doc_text is None:
        ws.append(_grad_fail(doc_rel, 0, f"读不到规范文档（{doc_rel}）——§3.4 对账面空跑"))
    else:
        doc_lines = doc_text.splitlines()
        span = _doc_section(doc_lines, "### 3.4")
        if span is None:
            ws.append(_grad_fail(doc_rel, 0,
                                 "规范文档里找不到 `### 3.4` 节（标题被改/删？）"))
        else:
            start, end = span
            section = doc_lines[start:end]
            if not any(md_rel in l for l in section):
                ws.append(Warning(doc_rel, start + 1,
                                  _GRAD_PFX + f"§3.4 缺生成物指针（必须出现 {md_rel}）",
                                  "warning"))
            manual = [(off, l) for off, l in enumerate(section)
                      if l.strip().startswith("|")]
            if manual:
                ws.append(Warning(doc_rel, start + 1 + manual[0][0],
                                  _GRAD_PFX + f"§3.4 不得保留手工表格行（发现 {len(manual)} 行；"
                                  f"表已迁到生成视图 {md_rel}）", "warning"))
    return ws, counts


# ─── 正反锚自检（第一条必须是阳性对照；合成输入直接喂 `_reconcile_upscale_grad` 本体）────

_ANCHOR_GRAD_REL = "kdx/probe_grad_manifest.lua"
_ANCHOR_GRAD_MD_REL = "kdx/generated/probe_grad_manifest.md"
_ANCHOR_GRAD_DOC_REL = "docs/probe_fsr_spec.md"
_ANCHOR_GRAD_SHADER = "kdx/shaders/probe_grad.slang"
_ANCHOR_GRAD_SOURCE = (
    "float probeGradA(float x)\n"
    "{\n"
    "    return x;\n"
    "}\n"
    "\n"
    "float probeGradB(float y)\n"
    "{\n"
    "    return y;\n"
    "}\n"
)

_GRAD_BASE_ROWS: list[dict] = [
    {
        "id": "grad_01", "pass": "1 prepare_inputs",
        "location": "`probe_grad.slang:1 probeGradA`",
        "anchors": [(_ANCHOR_GRAD_SHADER, "float probeGradA(float x)")],
        "nonDiff": "min/max 折点", "forwardPreserved": "保留",
        "backwardProxy": "次梯度", "reason": "折点", "paramRequired": "否",
    },
    {
        "id": "grad_02", "pass": "2 luma_pyramid",
        "location": "`probe_grad.slang:5 probeGradB`",
        "anchors": [(_ANCHOR_GRAD_SHADER, "float probeGradB(float y)")],
        "nonDiff": "floor", "forwardPreserved": "保留",
        "backwardProxy": "stop-grad", "reason": "整数坐标", "paramRequired": "是",
    },
]


def _grad_rows(*mutators) -> list[dict]:
    rows = copy.deepcopy(_GRAD_BASE_ROWS)
    for fn in mutators:
        fn(rows)
    return rows


def _grad_lua_str(s: str) -> str:
    return (s.replace("\\", "\\\\").replace('"', '\\"')
            .replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t"))


def _grad_manifest_text(rows: list[dict]) -> str:
    parts: list[str] = []
    for r in rows:
        anchors = "\n".join(
            f'                {{ file = "{_grad_lua_str(f)}", '
            f'anchor = "{_grad_lua_str(a)}" }},' for f, a in r["anchors"])
        parts.append(
            '        {\n'
            f'            id = "{_grad_lua_str(r["id"])}",\n'
            f'            pass = "{_grad_lua_str(r["pass"])}",\n'
            f'            location = "{_grad_lua_str(r["location"])}",\n'
            '            sourceAnchors = {\n'
            f'{anchors}\n'
            '            },\n'
            f'            nonDiff = "{_grad_lua_str(r["nonDiff"])}",\n'
            f'            forwardPreserved = "{_grad_lua_str(r["forwardPreserved"])}",\n'
            f'            backwardProxy = "{_grad_lua_str(r["backwardProxy"])}",\n'
            f'            reason = "{_grad_lua_str(r["reason"])}",\n'
            f'            paramRequired = "{_grad_lua_str(r["paramRequired"])}",\n'
            '        },')
    return "return {\n    rows = {\n" + "\n".join(parts) + "\n    },\n}\n"


def _grad_md_text(rows: list[dict]) -> str:
    head = (
        f"<!-- Auto-generated by reflection_tool from {_ANCHOR_GRAD_REL} — DO NOT EDIT -->\n"
        f"<!-- 唯一真相源 = {_ANCHOR_GRAD_REL}（改它然后 `just reflect`） -->\n"
        "\n# 固定梯度表（生成视图）\n\n"
        "| pass | 位置（file:line / 函数） | 非可导点 | 前向保持 | 反向代理 | 理由 | 首期参数必经 |\n"
        "|---|---|---|---|---|---|---|\n"
    )
    body = "".join(
        f"| {r['pass']} | {r['location']} | {r['nonDiff']} | {r['forwardPreserved']} | "
        f"{r['backwardProxy']} | {r['reason']} | {r['paramRequired']} |\n" for r in rows)
    return head + body


def _grad_doc_text(pointer: bool = True, manual_table: bool = False,
                   title: bool = True) -> str:
    out = ["# probe 规范", ""]
    if title:
        out += ["### 3.4 固定梯度表（8 pass 非可导点与反向代理）", ""]
    else:
        out += ["### 3.5 不是这一节", ""]
    if pointer:
        out += [f"> 固定梯度表生成视图：`{_ANCHOR_GRAD_MD_REL}`", ""]
    if manual_table:
        out += ["| pass | 位置（file:line / 函数） | 非可导点 | 前向保持 | 反向代理 | 理由 | 首期参数必经 |",
                "|---|---|---|---|---|---|---|",
                "| 1 prepare_inputs | probe | min | 保留 | 次梯度 | 折点 | 否 |", ""]
    out += ["---", "", "## 4. 运行期旋钮", ""]
    return "\n".join(out)


_GRAD_SOURCES_OK = {_ANCHOR_GRAD_SHADER: _ANCHOR_GRAD_SOURCE}
# 每条 = (名字, manifest 文本|None, md 文本|None, 文档文本|None, 源码映射, 期望 [(子串, severity)])
# 🔴 第一条必须是阳性对照：它不过 = 锚点把正常输入也判错，后面那些「报出来了」的断言就没有意义。
_UPSCALE_GRAD_ANCHORS: tuple[tuple[str, str | None, str | None, str | None,
                                   dict[str, str | None],
                                   tuple[tuple[str, str], ...]], ...] = (
    ("阳性对照：合法 manifest + 生成 md + §3.4 指针 + 合成源码 → 0 条",
     _grad_manifest_text(_GRAD_BASE_ROWS), _grad_md_text(_GRAD_BASE_ROWS),
     _grad_doc_text(), _GRAD_SOURCES_OK, ()),
    ("删 manifest 一条 row（md 仍 2 行）→ 报数据行数不一致（warning）",
     _grad_manifest_text(_grad_rows(lambda r: r.pop(1))), _grad_md_text(_GRAD_BASE_ROWS),
     _grad_doc_text(), _GRAD_SOURCES_OK,
     (("数据行数 2 != manifest rows 数 1", "warning"),)),
    ("改生成 md 一格 backwardProxy → 报列不一致并点名（warning）",
     _grad_manifest_text(_GRAD_BASE_ROWS),
     _grad_md_text(_grad_rows(lambda r: r[0].__setitem__("backwardProxy", "伪造代理"))),
     _grad_doc_text(), _GRAD_SOURCES_OK,
     (("列 'backwardProxy' 不一致", "warning"), ("grad_01", "warning"))),
    ("manifest 锚改成源码里不存在的片段 → 报锚漂 0 次（warning）",
     _grad_manifest_text(_grad_rows(
         lambda r: r[0].__setitem__("anchors", [(_ANCHOR_GRAD_SHADER, "float probeGradMissing(float z)")]))),
     _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("sourceAnchor", "warning"), ("出现 0 次", "warning"), ("grad_01", "warning"))),
    ("manifest 锚指向不存在的源码文件 → 报读不到（error）",
     _grad_manifest_text(_grad_rows(
         lambda r: r[0].__setitem__("anchors",
             [("kdx/shaders/probe_grad_missing.slang", "float probeGradA(float x)")]))),
     _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("读不到", "error"), ("sourceAnchor 文件", "error"))),
    ("§3.4 保留手工表格行 → 报不得保留手工表（warning）",
     _grad_manifest_text(_GRAD_BASE_ROWS), _grad_md_text(_GRAD_BASE_ROWS),
     _grad_doc_text(manual_table=True), _GRAD_SOURCES_OK,
     (("§3.4 不得保留手工表格行", "warning"),)),
    ("§3.4 缺生成物指针 → 报缺指针（warning）",
     _grad_manifest_text(_GRAD_BASE_ROWS), _grad_md_text(_GRAD_BASE_ROWS),
     _grad_doc_text(pointer=False), _GRAD_SOURCES_OK,
     (("§3.4 缺生成物指针", "warning"),)),
    ("§3.4 标题丢失 → 报找不到节（error）",
     _grad_manifest_text(_GRAD_BASE_ROWS), _grad_md_text(_GRAD_BASE_ROWS),
     _grad_doc_text(title=False), _GRAD_SOURCES_OK,
     (("找不到 `### 3.4`", "error"),)),
    ("manifest 读不到 → 报失效（error），不静默全绿",
     None, _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("读不到固定梯度 manifest", "error"),)),
    ("manifest 解析失败（缺 `return {`）→ 报失效（error）",
     "rows = { }", _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("Lua 解析失败", "error"),)),
    ("manifest 在 `key =` 处截断（解析器抛 IndexError）→ 仍报失效（error，不崩进程）",
     "return { rows = { { id = ", _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(),
     _GRAD_SOURCES_OK, (("Lua 解析异常", "error"),)),
    ("manifest rows 为空（扫描面 0 条）→ 报失效（error）",
     "return {\n    rows = {},\n}\n", _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(),
     _GRAD_SOURCES_OK, (("解析出 0 条", "error"), ("扫描面为空", "error"))),
    ("manifest rows 非数组 → 报失效（error）",
     'return {\n    rows = "oops",\n}\n', _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(),
     _GRAD_SOURCES_OK, (("不是数组", "error"),)),
    ("manifest id 重复 → 报结构违规（error）",
     _grad_manifest_text(_grad_rows(lambda r: r[1].__setitem__("id", "grad_01"))),
     _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("id 重复", "error"),)),
    ("manifest 单元格含 `|` → 报破坏 md 表（error）",
     _grad_manifest_text(_grad_rows(lambda r: r[0].__setitem__("reason", "a|b"))),
     _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("含 '|'", "error"),)),
    ("manifest sourceAnchors 为空 → 报结构违规（error）",
     _grad_manifest_text(_grad_rows(lambda r: r[0].__setitem__("anchors", []))),
     _grad_md_text(_GRAD_BASE_ROWS), _grad_doc_text(), _GRAD_SOURCES_OK,
     (("sourceAnchors 为空", "error"),)),
    ("生成 md 读不到 → 报失效（error）",
     _grad_manifest_text(_GRAD_BASE_ROWS), None, _grad_doc_text(), _GRAD_SOURCES_OK,
     (("读不到生成 md", "error"),)),
    ("生成 md 缺表头分隔行 → 报结构缺失（error）",
     _grad_manifest_text(_GRAD_BASE_ROWS), "# empty md\n\nAuto-generated\nDO NOT EDIT\nkdx/probe_grad_manifest.lua\n",
     _grad_doc_text(), _GRAD_SOURCES_OK,
     (("找不到 Markdown 表格", "error"),)),
    ("规范文档读不到 → 报失效（error）",
     _grad_manifest_text(_GRAD_BASE_ROWS), _grad_md_text(_GRAD_BASE_ROWS), None,
     _GRAD_SOURCES_OK, (("读不到规范文档", "error"),)),
)


def _grad_anchor_fail(name: str, why: str) -> Warning:
    return Warning("tools/checks/rules_math_view.py", 0,
                   f"固定梯度 manifest 规则自检失效：「{name}」{why}", "error")


def _upscale_grad_anchor_self_check() -> list[Warning]:
    """正反锚自检（在规则开头跑）：合成输入喂 `_reconcile_upscale_grad` 本体。"""
    out: list[Warning] = []
    for name, m_text, md_text, doc_text, sources, want in _UPSCALE_GRAD_ANCHORS:
        found, _counts = _reconcile_upscale_grad(
            m_text, md_text, doc_text, sources.get,
            manifest_rel=_ANCHOR_GRAD_REL, md_rel=_ANCHOR_GRAD_MD_REL,
            doc_rel=_ANCHOR_GRAD_DOC_REL)
        if not want:
            if found:
                detail = "；".join(f"[{w.severity}] {w.msg}" for w in found[:3])
                out.append(_grad_anchor_fail(
                    name, f"是阳性对照，期望 0 条，实得 {len(found)} 条：{detail}"))
            continue
        for sub, sev in want:
            if not any(sub in w.msg and w.severity == sev for w in found):
                detail = ("；".join(f"[{w.severity}] {w.msg}" for w in found) or "0 条")
                out.append(_grad_anchor_fail(
                    name, f"期望报出 {sev} 级且含 {sub!r} 的条目，实得：{detail}"))
    return out


# ─── 主规则与读数 ────────────────────────────────────────────────────────────

def upscale_grad_manifest_checks() -> list[Warning]:
    """固定梯度表 manifest 对账（manifest ↔ 生成 md ↔ 规范 §3.4 ↔ 源码锚）。"""
    ws = _upscale_grad_anchor_self_check()
    GRAD_SCAN.clear()
    cache: dict[str, str | None] = {}

    def load_source(rel: str) -> str | None:
        if rel not in cache:
            cache[rel] = read_text(Path(ROOT) / rel)
        return cache[rel]

    found, counts = _reconcile_upscale_grad(
        read_text(Path(ROOT) / UPSCALE_GRAD_MANIFEST),
        read_text(Path(ROOT) / UPSCALE_GRAD_MANIFEST_MD),
        read_text(Path(ROOT) / FSR_SPEC_MD),
        load_source)
    GRAD_SCAN.update(counts)
    ws.extend(found)
    return ws


def upscale_grad_readout() -> str:
    """最近一次执行的覆盖面读数；空串 = 规则没跑到（main.py 据此报「本次未执行」）。"""
    if not GRAD_SCAN:
        return ""
    if GRAD_SCAN.get("rows", 0) == 0:
        return "**扫描面为空**（见上面的 ERROR）"
    return (f"{GRAD_SCAN.get('rows', 0)} 行 / 源码锚 {GRAD_SCAN.get('源码锚', 0)}"
            f" / 视图 {GRAD_SCAN.get('视图行', 0)} 行")
