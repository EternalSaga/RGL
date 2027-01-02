"""数学视图 mathOps 清单对账（阶段 1 第 5 小步；docs/数学视图_规范.md）。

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
   mirrorModule / mirrorAnchor / returnType`、`params`（逐参数 name/type/顺序 + JSON 侧
   `out/inOut` 必须 false）、`boundaryOpIds`（数组逐项一致）；JSON 侧 `differentiable/noDiff`
   必须存在且是 bool（值不参与 schema 对账——它们来自 Slang 反射修饰符，不是 schema 声明）。
   mirror 字段口径 = 可选（无镜像的 op 两边都不写 ⟹ 归一为空串后逐字段相等；既有 27 条 JSON
   形态不变）；schema 里若只填一半 = schema 自身约束 error。
2. **源码锚**：每条 op 的 `sourceModule` 文件可读；`sourceAnchor` 非空且在文件**原始文本**里
   恰好出现 1 次（0 次 = 锚漂，>1 次 = 锚不唯一）。按原文计数（不剥注释）——把签名抄进注释
   同样造成「锚不唯一」，那正是要求消歧的形态。
3. **镜像锚（CPU 镜像，可选）**：成对的 `mirrorModule` / `mirrorAnchor` 都非空时，
   `mirrorModule` 文件必须可读（读不到 = error 规则失效）；`mirrorAnchor` 在该文件**原始文本**
   里恰好出现 1 次（0 次 = 锚漂、>1 次 = 锚不唯一，均 warning）。只填一半 = error（与
   `reflection_tool.cpp::validateMathOpsSchema` 成对约束同口径）。
4. **schema 自身约束**（与 `tools/reflection_tool.cpp::validateMathOpsSchema` 同口径）：
   必填字段非空、`diff` 在合法词表内（含 `autoBwdThinWrapper`）、
   `diff ∈ {manualAdjoint, autoBwdThinWrapper} ⇔ adjointEntry 非空`、
   `mirrorModule/mirrorAnchor` 成对（要么都空、要么都非空）、
   参数 name/type 非空、op `name` 不得重复。

**不覆盖面（明写）**：不重新跑 Slang 反射（`just reflect` 才是反射对账面，本规则是纯文本；
schema↔JSON 两侧可以一起陈旧）；不比 shader 里函数体数学表达式（那是梯度夹具/门的事）；
不校验 `passState` 词表是否存在（那是 `kdx/base/core/pass_vocabulary.cppm` 与
`kdx/base/upscale_training/training_pass_states.cppm` 的编译期/测试面）。

## severity 口径（照 rules_reflection / rules_rpc 的两档）

- **对账不一致 = warning**：schema↔JSON 字段/顺序/参数/数组不一致、源码锚/镜像锚漂移或不唯一。
- **规则自身失效 = error**：schema/JSON 读不到、Lua/JSON 解析失败、`mathOps`/`ops` 非数组
  或扫出 0 条、`sourceModule`/`mirrorModule` 读不到（该 op 的锚面空跑）、schema 自身约束违规
  （mirror 只填一半等；C++ 生成器会拒绝这份 schema，reflection_tool 已判 FAIL）、自检锚点失效。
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

模块级 `SCAN` 记 `{"ops", "源码锚", "镜像锚", "字段对账"}`；`main.py` 每次构建打印
`[style-check] mathOps 清单: <N> 条 / 源码锚 <N> / 镜像锚 <N> / 字段对账 <N>`。读数函数名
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

from config import (FSR_SPEC_MD, MATH_OPS_JSON, MATH_OPS_SCHEMA, MATH_RECIPE_CATALOGS,
                    MATH_RECIPE_COMPUTE_BINDINGS_CPPM, MATH_RECIPE_CONSTANT_FILES,
                    MATH_RECIPE_EXEC_METADATA_JSON,
                    MATH_RECIPE_TRAINING_COMPUTE_BINDINGS_CPPM,
                    MATH_RECIPE_TRAINING_EXEC_METADATA_JSON, MATH_RECIPE_VIEW_CATALOGS,
                    ROOT,
                    UPSCALE_GRAD_MANIFEST, UPSCALE_GRAD_MANIFEST_MD,
                    UPSCALE_PARAM_REGISTRY_BACKWARD, UPSCALE_PARAM_REGISTRY_IMPL,
                    UPSCALE_PUSH_CONTEXT_CPPM, UPSCALE_TYPES_CPPM)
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
# 可选成对镜像字段（两端缺省归一为空串；只在非空时由生成物落地）
_MIRROR_FIELDS = ("mirrorModule", "mirrorAnchor")
# 必填非空字段（validateMathOpsSchema 的 require 清单；diff 另按合法词表判）
_SCHEMA_REQUIRED = ("name", "passState", "sourceModule", "entry", "sourceAnchor",
                    "returnType")
_DIFF_VALUES = ("autoBwd", "manualAdjoint", "nonDiff", "autoBwdThinWrapper")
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
        requires_entry = diff in ("manualAdjoint", "autoBwdThinWrapper")
        if requires_entry and not adj:
            ws.append(_fail(schema_rel, line,
                            f"{where}: diff={diff} 但 adjointEntry 为空"))
        if not requires_entry and adj:
            ws.append(_fail(schema_rel, line,
                            f"{where}: diff='{diff}' 但 adjointEntry='{adj}' 非空"
                            "（只有 manualAdjoint / autoBwdThinWrapper 可填）"))
        mirror_vals: dict[str, str] = {}
        for mf in _MIRROR_FIELDS:
            mv = op.get(mf)
            if mv is None:
                mirror_vals[mf] = ""
            elif not isinstance(mv, str):
                ws.append(_fail(schema_rel, line,
                                f"{where}: '{mf}' 不是字符串（实际 {_type_name(mv)}）"))
                mirror_vals[mf] = ""
            else:
                mirror_vals[mf] = mv
        if bool(mirror_vals["mirrorModule"]) != bool(mirror_vals["mirrorAnchor"]):
            ws.append(_fail(schema_rel, line,
                            f"{where}: mirrorModule/mirrorAnchor 必须成对（要么都空、要么"
                            f"都非空）——mirrorModule={mirror_vals['mirrorModule']!r} "
                            f"mirrorAnchor={mirror_vals['mirrorAnchor']!r}"))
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
        # 可选镜像字段：缺省 = 空串（无镜像 op 两边都不写，既有 JSON 形态不变）
        for mf in _MIRROR_FIELDS:
            counts["字段对账"] += 1
            smv = op.get(mf)
            smv = smv if isinstance(smv, str) else ""
            if mf in jop and not isinstance(jop.get(mf), str):
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{name}' 的字段 '{mf}' 不是字符串"
                                  f"（实际 {_type_name(jop.get(mf))}）", "warning"))
                continue
            jmv = jop.get(mf, "")
            if smv != jmv:
                ws.append(Warning(json_rel, jline,
                                  _PFX + f"op '{name}' 的字段 '{mf}' 不一致："
                                  f"schema {schema_rel}:{sline} 是 {smv!r}，JSON 是 {jmv!r}"
                                  "（生成物是产物：改 schema 后 just reflect，别手改）",
                                  "warning"))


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


# ─── 面 2b：镜像锚（mirrorModule 可读 + mirrorAnchor 恰好出现 1 次）─────────────────

def _mirror_anchor_issues(ws: list[Warning], schema_ops: list,
                          load_source: Callable[[str], str | None],
                          counts: dict[str, int]) -> None:
    for op in schema_ops:
        if not isinstance(op, dict):
            continue
        name = op.get("name") if isinstance(op.get("name"), str) else ""
        module = op.get("mirrorModule") if isinstance(op.get("mirrorModule"), str) else ""
        anchor = op.get("mirrorAnchor") if isinstance(op.get("mirrorAnchor"), str) else ""
        if not module or not anchor:
            continue  # 空值/只填一半已由 schema 约束报 error，不重复报一次误导性锚漂
        src = load_source(module)
        if src is None:
            ws.append(_fail(module, 0,
                            f"op '{name}' 的 mirrorModule '{module}' 读不到（不存在/改名/"
                            "搬走？）——这条 op 的镜像锚面空跑"))
            continue
        n = src.count(anchor)
        if n == 1:
            counts["镜像锚"] += 1
        elif n == 0:
            ws.append(Warning(module, 0,
                              _PFX + f"op '{name}' 的 mirrorAnchor 在 {module} 里出现 0 次"
                              f"（锚漂：CPU 函数签名改了/文件搬了？锚必须逐字存在）："
                              f"{anchor!r}", "warning"))
        else:
            line = _line_of(src, anchor)
            ws.append(Warning(module, line,
                              _PFX + f"op '{name}' 的 mirrorAnchor 在 {module} 里出现 {n} 次"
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
    counts = {"ops": 0, "源码锚": 0, "镜像锚": 0, "字段对账": 0}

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
    _mirror_anchor_issues(ws, schema_ops, load_source, counts)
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
_MUT_THIN = _ops(lambda o: o[0].update(
    {"diff": "autoBwdThinWrapper", "adjointEntry": "probeWrapper"}))
_MUT_THIN_NOENTRY = _ops(lambda o: o[0].update(
    {"diff": "autoBwdThinWrapper", "adjointEntry": ""}))
_MUT_AUTOBWD_ENTRY = _ops(lambda o: o[0].__setitem__("adjointEntry", "probeWrapper"))
_ANCHOR_SCHEMA_THIN = _ANCHOR_SCHEMA.replace(
    '            diff = "autoBwd",\n            adjointEntry = "",',
    '            diff = "autoBwdThinWrapper",\n            adjointEntry = "probeWrapper",', 1)
_ANCHOR_SCHEMA_THIN_NOENTRY = _ANCHOR_SCHEMA.replace(
    '            diff = "autoBwd",\n            adjointEntry = "",',
    '            diff = "autoBwdThinWrapper",\n            adjointEntry = "",', 1)
_ANCHOR_SCHEMA_AUTOBWD_ENTRY = _ANCHOR_SCHEMA.replace(
    '            diff = "autoBwd",\n            adjointEntry = "",',
    '            diff = "autoBwd",\n            adjointEntry = "probeWrapper",', 1)

_SOURCES_OK = {_ANCHOR_MODULE: _ANCHOR_SOURCE}
_SOURCE_DOUBLED = _ANCHOR_SOURCE + "\n" + _ANCHOR_SOURCE

# 镜像锚合成夹具（CPU 镜像模块 + 成对 mirror 字段；probeAdd 的 CPU 定义签名片段）
_ANCHOR_MIRROR_MODULE = "kdx/base/probe_math_mirror.cppm"
_ANCHOR_MIRROR_ANCHOR = "float probeAdd(float a, float b) {"
_ANCHOR_MIRROR_SOURCE = (
    "export " + _ANCHOR_MIRROR_ANCHOR + "\n"
    "    return a + b;\n"
    "}\n"
)
_SOURCES_MIRROR = {**_SOURCES_OK, _ANCHOR_MIRROR_MODULE: _ANCHOR_MIRROR_SOURCE}
_SOURCES_MIRROR_DOUBLED = {
    **_SOURCES_OK,
    _ANCHOR_MIRROR_MODULE: _ANCHOR_MIRROR_SOURCE + "\n" + _ANCHOR_MIRROR_SOURCE,
}
_ANCHOR_SCHEMA_MIRROR = _ANCHOR_SCHEMA.replace(
    '            sourceAnchor = "float probeAdd(float a, float b)",\n',
    '            sourceAnchor = "float probeAdd(float a, float b)",\n'
    f'            mirrorModule = "{_ANCHOR_MIRROR_MODULE}",\n'
    f'            mirrorAnchor = "{_ANCHOR_MIRROR_ANCHOR}",\n',
    1)
_ANCHOR_SCHEMA_MIRROR_HALF = _ANCHOR_SCHEMA.replace(
    '            sourceAnchor = "float probeAdd(float a, float b)",\n',
    '            sourceAnchor = "float probeAdd(float a, float b)",\n'
    f'            mirrorModule = "{_ANCHOR_MIRROR_MODULE}",\n',
    1)
_ANCHOR_SCHEMA_MIRROR_DRIFT = _ANCHOR_SCHEMA_MIRROR.replace(
    _ANCHOR_MIRROR_ANCHOR, "float probeAdd(float a, float b, float c) {", 1)
_MUT_MIRROR = _ops(lambda o: o[0].update(
    {"mirrorModule": _ANCHOR_MIRROR_MODULE, "mirrorAnchor": _ANCHOR_MIRROR_ANCHOR}))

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
    ("autoBwdThinWrapper 带 adjointEntry → 合法（阳性变体，0 条）",
     _ANCHOR_SCHEMA_THIN, _jtext(_MUT_THIN), _SOURCES_OK, ()),
    ("autoBwdThinWrapper 缺 adjointEntry → schema 约束 error",
     _ANCHOR_SCHEMA_THIN_NOENTRY, _jtext(_MUT_THIN_NOENTRY), _SOURCES_OK,
     (("autoBwdThinWrapper 但 adjointEntry 为空", "error"),)),
    ("autoBwd 带 adjointEntry → schema 约束 error",
     _ANCHOR_SCHEMA_AUTOBWD_ENTRY, _jtext(_MUT_AUTOBWD_ENTRY), _SOURCES_OK,
     (("diff='autoBwd' 但 adjointEntry='probeWrapper' 非空", "error"),)),
    ("schema/JSON diff 不一致（thin vs autoBwd）→ 报字段 diff 不一致 warning",
     _ANCHOR_SCHEMA_THIN, _jtext(_ops()), _SOURCES_OK,
     (("字段 'diff' 不一致", "warning"),)),
    ("阳性变体：成对 mirror 字段 + 镜像锚唯一 → 0 条",
     _ANCHOR_SCHEMA_MIRROR, _jtext(_MUT_MIRROR), _SOURCES_MIRROR, ()),
    ("mirrorAnchor 在 mirrorModule 里出现 0 次 → 报镜像锚漂（warning）",
     _ANCHOR_SCHEMA_MIRROR_DRIFT, _jtext(_ops(lambda o: o[0].update(
         {"mirrorModule": _ANCHOR_MIRROR_MODULE,
          "mirrorAnchor": "float probeAdd(float a, float b, float c) {"}))),
     _SOURCES_MIRROR,
     (("mirrorAnchor", "warning"), ("出现 0 次", "warning"))),
    ("mirrorAnchor 在 mirrorModule 里出现 2 次 → 报镜像锚不唯一（warning）",
     _ANCHOR_SCHEMA_MIRROR, _jtext(_MUT_MIRROR), _SOURCES_MIRROR_DOUBLED,
     (("出现 2 次", "warning"), ("锚必须唯一", "warning"))),
    ("mirrorModule 读不到 → 报失效（error，该 op 镜像锚面空跑）",
     _ANCHOR_SCHEMA_MIRROR, _jtext(_MUT_MIRROR), _SOURCES_OK,
     (("mirrorModule", "error"), ("读不到", "error"))),
    ("mirror 只填一半（仅 mirrorModule）→ schema 约束 error",
     _ANCHOR_SCHEMA_MIRROR_HALF, _jtext(_ops()), _SOURCES_MIRROR,
     (("mirrorModule/mirrorAnchor 必须成对", "error"),)),
    ("schema 有 mirror 而 JSON 缺 mirror 字段 → 报字段 mirrorModule 不一致 warning",
     _ANCHOR_SCHEMA_MIRROR, _jtext(_ops()), _SOURCES_MIRROR,
     (("字段 'mirrorModule' 不一致", "warning"),)),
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
    # 阳性镜像锚必须真的被计数（否则「0 条警告」可能只是镜像锚面根本没跑）
    _found, counts = _reconcile(_ANCHOR_SCHEMA_MIRROR, _jtext(_MUT_MIRROR),
                                _SOURCES_MIRROR.get,
                                schema_rel=_ANCHOR_SCHEMA_REL,
                                json_rel=_ANCHOR_JSON_REL)
    if counts.get("镜像锚") != 1 or counts.get("源码锚") != 2:
        out.append(_anchor_fail("阳性镜像锚读数",
            f"期望 源码锚=2 / 镜像锚=1，实得 源码锚={counts.get('源码锚')} / "
            f"镜像锚={counts.get('镜像锚')}"))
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
            f" / 镜像锚 {SCAN.get('镜像锚', 0)}"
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


# ═══════════════════════════════════════════════════════════════════════════════
# MathRecipe 对账（阶段 3 P3 + 阶段 4 P4-A；docs/数学视图_规范.md；docs/风格检查规则.md §30）
# 三份目录文件（impl / training_mask / training_accum）的 @recipe-data 标记区并成一个
# 数据面；对账 = 引用存在性 + source/相位族/前置依赖 + 集合级无环。
# ═══════════════════════════════════════════════════════════════════════════════

# 最近一次执行的覆盖面读数（与 mathOps / grad 的 SCAN 分开，避免互相覆盖）
RECIPE_SCAN: dict[str, int] = {}

_RECIPE_PFX = "MathRecipe 对账："
_RECIPE_FAIL_PFX = "MathRecipe 对账失效："

_BOUNDARY_KINDS = ("imageSampleBilinear", "imageStoreQuant", "bufferToImageUnpack",
                   "fixedPointScatterAccum", "historyDetach", "steClamp", "roundFloor",
                   "bitCast", "branchFallback", "singularityGuard",
                   "fixedOrderReduction")

_CONST_RX = re.compile(
    r'export\s+inline\s+constexpr\s+std::string_view\s+(k\w+)\s*=\s*"((?:[^"\\]|\\.)*)"\s*;')
_VIEW_NAME_RX = re.compile(
    r'viewName\s*=\s*(?:"((?:[^"\\]|\\.)*)"|([A-Za-z_]\w*))')
_CPP_ARRAY_DECL_RX = re.compile(
    r'std\s*::\s*array\s*<[^<>]+>\s+(k\w+)\s*(?:=\s*)?\{')


def _recipe_fail(rel: str, line: int, msg: str) -> Warning:
    """规则自身失效（读不到/解析失败/扫描面为空/自检锚失效）= error。"""
    return Warning(rel, line, _RECIPE_FAIL_PFX + msg, "error")


def _strip_cpp_comments(text: str) -> str:
    """剥 // 与 /* */ 注释（保留字符串字面量与换行；不改变列结构太多，够解析用）。"""
    out: list[str] = []
    i, n = 0, len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == '"':
                    j += 1
                    break
                j += 1
            out.append(text[i:j])
            i = j
            continue
        if text.startswith("//", i):
            j = text.find("\n", i)
            if j < 0:
                break
            i = j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            end = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, end))
            i = end
            continue
        out.append(ch)
        i += 1
    return "".join(out)


class _CppInitError(ValueError):
    pass


class _CppInitParser:
    """极简 C++ 初始化列表解析器（只服务 recipe 目录表的固定数据形态）。"""

    def __init__(self, text: str, pos: int = 0):
        self.s = text
        self.i = pos
        self.n = len(text)

    def parse(self):
        value = self.value()
        self.skip()
        if self.i != self.n:
            raise _CppInitError(f"尾部多余字符 at {self.i}: {self.s[self.i:self.i + 20]!r}")
        return value

    def skip(self) -> None:
        while self.i < self.n and self.s[self.i].isspace():
            self.i += 1

    def value(self):
        self.skip()
        if self.i >= self.n:
            raise _CppInitError("空表达式")
        ch = self.s[self.i]
        if ch == "{":
            return self.braced()
        if ch == '"':
            parts = [self.string()]
            while True:
                self.skip()
                if self.i < self.n and self.s[self.i] == '"':
                    parts.append(self.string())
                else:
                    break
            return "".join(parts)
        if ch.isdigit() or (ch in "+-" and self.i + 1 < self.n
                            and self.s[self.i + 1].isdigit()):
            return self.number()
        if ch.isalpha() or ch == "_":
            return self.ident()
        raise _CppInitError(f"意外字符 {ch!r} at {self.i}")

    def braced(self):
        self.i += 1
        items: list = []
        fields: dict = {}
        designated = False
        while True:
            self.skip()
            if self.i >= self.n:
                raise _CppInitError("未闭合的 {")
            if self.s[self.i] == "}":
                self.i += 1
                break
            if self.s[self.i] == ".":
                self.i += 1
                name = self.ident_text()
                self.skip()
                if self.i >= self.n or self.s[self.i] != "=":
                    raise _CppInitError(f"指示初始化缺 '=' at {self.i}")
                self.i += 1
                fields[name] = self.value()
                designated = True
            else:
                items.append(self.value())
            self.skip()
            if self.i < self.n and self.s[self.i] == ",":
                self.i += 1
                continue
            self.skip()
            if self.i < self.n and self.s[self.i] == "}":
                self.i += 1
                break
            raise _CppInitError(f"期望 ',' 或 '}}' at {self.i}")
        return fields if designated else items

    def string(self) -> str:
        self.i += 1
        out: list[str] = []
        while self.i < self.n:
            ch = self.s[self.i]
            self.i += 1
            if ch == '"':
                return "".join(out)
            if ch == "\\":
                if self.i >= self.n:
                    raise _CppInitError("转义截断")
                esc = self.s[self.i]
                self.i += 1
                out.append({"n": "\n", "t": "\t", "r": "\r", '"': '"',
                            "\\": "\\"}.get(esc, esc))
            else:
                out.append(ch)
        raise _CppInitError("未闭合字符串")

    def number(self):
        start = self.i
        if self.s[self.i] in "+-":
            self.i += 1
        while self.i < self.n:
            ch = self.s[self.i]
            if ch.isdigit() or ch == ".":
                self.i += 1
            elif ch in "eE" and self.i + 1 < self.n and self.s[self.i + 1] in "+-0123456789":
                self.i += 1
            else:
                break
        raw = self.s[start:self.i]
        while self.i < self.n and self.s[self.i] in "uUlLfF":
            self.i += 1
        while raw and raw[-1] in "uUlLfF":
            raw = raw[:-1]
        try:
            return float(raw) if any(c in raw for c in ".eE") else int(raw)
        except ValueError as exc:
            raise _CppInitError(f"数字非法 {raw!r}") from exc

    def ident_text(self) -> str:
        start = self.i
        while self.i < self.n and (self.s[self.i].isalnum() or self.s[self.i] in "_:"):
            self.i += 1
        return self.s[start:self.i]

    def ident(self):
        ident = self.ident_text()
        if ident == "true":
            return True
        if ident == "false":
            return False
        self.skip()
        if self.i < self.n and self.s[self.i] == "{":
            inner = self.braced()
            if isinstance(inner, list) and len(inner) == 1:
                return inner[0]
            return inner
        return ident


def _find_matching_brace(text: str, open_at: int) -> int:
    """从 `{` 起找配对 `}`（字符串/转义感知）；找不到 = -1。"""
    depth = 0
    i = open_at
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == '"':
                    i += 1
                    break
                i += 1
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _resolve_env(value, env: dict, _seen: frozenset = frozenset()):
    """把解析出的初始化树里「指向常量表名」的标识符递归替换成对应值（带环保护）。"""
    if isinstance(value, str):
        if value in env and value not in _seen:
            return _resolve_env(env[value], env, _seen | {value})
        return value
    if isinstance(value, list):
        return [_resolve_env(v, env, _seen) for v in value]
    if isinstance(value, dict):
        return {k: _resolve_env(v, env, _seen) for k, v in value.items()}
    return value


def _parse_cpp_array_decls_raw(region_text: str) -> tuple[dict, str | None]:
    """解析一段 C++ 源里的 `std::array<...> kName{{...}}` 常量表声明（未解析标识符引用）。"""
    code = _strip_cpp_comments(region_text)
    pos = 0
    raw: dict = {}
    while True:
        m = _CPP_ARRAY_DECL_RX.search(code, pos)
        if not m:
            break
        name = m.group(1)
        open_at = m.end() - 1
        close_at = _find_matching_brace(code, open_at)
        if close_at < 0:
            return {}, f"常量表 {name} 的初始化列表未闭合"
        try:
            value = _CppInitParser(code[open_at:close_at + 1]).parse()
        except _CppInitError as exc:
            return {}, f"常量表 {name} 解析失败：{exc}"
        if isinstance(value, list) and len(value) == 1 and isinstance(value[0], list):
            value = value[0]
        elif isinstance(value, list) and len(value) == 1 and isinstance(value[0], dict):
            value = value[0]
        raw[name] = value
        pos = close_at + 1
    return raw, None


def _cpp_region(text: str, tag: str) -> str | None:
    begin = f"// @recipe-data.begin {tag}"
    end = f"// @recipe-data.end {tag}"
    b = text.find(begin)
    e = text.find(end)
    if b < 0 or e < 0 or e <= b:
        return None
    return text[b + len(begin):e]


def _parse_constants(constants_text: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for m in _CONST_RX.finditer(constants_text):
        out[m.group(1)] = m.group(2).replace('\\"', '"').replace("\\\\", "\\")
    return out


def _parse_view_catalog(view_text: str, constants: dict[str, str]) -> tuple[set[str], list[str]]:
    """解析 math_view_catalog 的 viewName 集合（符号取契约常量；未解析 = 失效原因）。"""
    code = _strip_cpp_comments(view_text)
    views: set[str] = set()
    errors: list[str] = []
    for m in _VIEW_NAME_RX.finditer(code):
        literal, sym = m.group(1), m.group(2)
        if literal is not None:
            views.add(literal)
            continue
        if sym in ("viewName",):
            continue
        resolved = constants.get(sym)
        if resolved is None:
            errors.append(f"视图目录里的 viewName 符号 {sym} 无法解析成契约常量")
            continue
        views.add(resolved)
    return views, errors


def _recipe_symbol(value) -> str:
    """取枚举/限定标识符的尾段（`MathResourceKind::image` → `image`）。"""
    return value.split("::")[-1] if isinstance(value, str) else ""


def _parse_manifest_rows(text: str) -> tuple[set[str], dict[str, str], str | None]:
    try:
        root = parse_lua_table(text)
    except LuaParseError as exc:
        return set(), {}, f"upscale_grad_manifest Lua 解析失败：{exc}"
    except Exception as exc:  # noqa: BLE001
        return set(), {}, f"upscale_grad_manifest Lua 解析异常（{type(exc).__name__}: {exc}）"
    if not isinstance(root, dict) or not isinstance(root.get("rows"), list):
        return set(), {}, "upscale_grad_manifest 缺 rows 数组"
    if not root["rows"]:
        return set(), {}, "upscale_grad_manifest rows 为空（扫描面为空）"
    ids: set[str] = set()
    pass_of: dict[str, str] = {}
    for row in root["rows"]:
        if isinstance(row, dict) and isinstance(row.get("id"), str):
            ids.add(row["id"])
            if isinstance(row.get("pass"), str):
                pass_of[row["id"]] = row["pass"]
    if not ids:
        return set(), {}, "upscale_grad_manifest 解析不到 row id"
    return ids, pass_of, None


def _parse_math_ops(text: str) -> tuple[dict[str, dict], str | None]:
    try:
        root = json.loads(text)
    except ValueError as exc:
        return {}, f"math_ops.json JSON 解析失败：{exc}"
    if not isinstance(root, dict) or not isinstance(root.get("ops"), list):
        return {}, "math_ops.json 缺 ops 数组"
    if not root["ops"]:
        return {}, "math_ops.json ops 为空（扫描面为空）"
    ops: dict[str, dict] = {}
    for op in root["ops"]:
        if isinstance(op, dict) and isinstance(op.get("name"), str):
            ops[op["name"]] = op
    if not ops:
        return {}, "math_ops.json 解析不到 op name"
    return ops, None


_CPP_KIND_TO_JSON = {
    "Int32": "int32", "Uint32": "uint32", "Float": "float", "Bool": "bool",
    "Ivec2": "ivec2", "Ivec3": "ivec3", "Ivec4": "ivec4",
    "Vec2": "vec2", "Vec3": "vec3", "Vec4": "vec4", "Mat4": "mat4",
    "Other": "other",
}
_DISPATCH_PUSH_FIELDS = ("width", "height")
_VALID_ROLES = ("graphView", "paramBuffer", "externalSlot", "sampler")
_VALID_EXTERNAL_SLOTS = ("none", "exposure", "reactivityMask")
_VALID_SAMPLER_ROLES = ("none", "linearClamp")
_VALID_PHASE_ROLES = ("none", "current", "opposite")
_VALID_PHASE_GROUPS = ("none", "internalUpscaled", "accumulation", "lumaHistory",
                       "currentLuma")
_VALID_PHASES = ("single", "phaseA", "phaseB")
_VALID_EDGE_POLICIES = ("normal", "historyDetach")
_VALID_SOURCES = ("catalogView", "chainColorInput")
_VALID_DIRECTIONS = ("input", "output")
_VALID_USAGES = ("sampleRead", "storageRead", "storageImageWrite")


def _parse_exec_metadata(text: str | None,
                         source: str = "compute_exec_metadata.json"
                         ) -> tuple[dict[str, dict], str | None]:
    if text is None:
        return {}, f"读不到反射执行元数据（{source}）——push/entry/binding 面空跑"
    try:
        root = json.loads(text)
    except ValueError as exc:
        return {}, f"反射执行元数据 JSON 解析失败（{source}）：{exc}"
    if not isinstance(root, dict) or not isinstance(root.get("shaders"), list):
        return {}, "反射执行元数据缺 shaders 数组"
    if not root["shaders"]:
        return {}, "反射执行元数据 shaders 为空（扫描面为空）"
    out: dict[str, dict] = {}
    for item in root["shaders"]:
        if not isinstance(item, dict) or not isinstance(item.get("shader"), str):
            return {}, "反射执行元数据条目缺 shader 名"
        if item["shader"] in out:
            return {}, f"反射执行元数据 shader 键重复：{item['shader']}"
        if not isinstance(item.get("pushFields"), list):
            return {}, f"反射执行元数据 {item['shader']} 缺 pushFields"
        out[item["shader"]] = item
    return out, None


def _parse_compute_bindings(text: str | None, source: str = "compute_bindings_generated"
                            ) -> tuple[dict[str, list[dict]], str | None]:
    if text is None:
        return {}, f"读不到 {source}.cppm——binding 覆盖面对账面空跑"
    arrays: dict[str, list[dict]] = {}
    # Stage 6（债-242）起同名模板按 symbol prefix 产两族数组/表名：
    #   基础 = kComputeBindings_* / kComputeBindingTables；
    #   训练 = kTrainingComputeBindings_* / kTrainingComputeBindingTables。
    for m in re.finditer(
            r'inline\s+constexpr\s+std::array<RgComputeBinding,\s*\d+>\s+'
            r'(k(?:Training)?ComputeBindings_\w+)\s*\{\{(.*?)\}\};', text, re.S):
        rows: list[dict] = []
        for rm in re.finditer(
                r'\{\s*"([^"]+)"\s*,\s*(\d+)\s*,\s*(true|false)\s*,\s*(true|false)\s*\}',
                m.group(2)):
            rows.append({"name": rm.group(1), "binding": int(rm.group(2)),
                         "writable": rm.group(3) == "true",
                         "readable": rm.group(4) == "true"})
        arrays[m.group(1)] = rows
    table_m = re.search(r'(k(?:Training)?ComputeBindingTables)\s*\{\{(.*?)\}\};', text, re.S)
    if table_m is None:
        return {}, f"{source} 缺 kComputeBindingTables 表（形态变了？）"
    out: dict[str, list[dict]] = {}
    for tm in re.finditer(
            r'\{\s*"([^"]+)"\s*,\s*std::span<const\s+RgComputeBinding>\(\s*'
            r'(k(?:Training)?ComputeBindings_\w+)\s*\)\s*\}', table_m.group(2)):
        shader, arr = tm.group(1), tm.group(2)
        if arr not in arrays:
            return {}, f"{source} 表引用了未知数组 {arr}"
        out[shader] = arrays[arr]
    for tm in re.finditer(
            r'\{\s*"([^"]+)"\s*,\s*std::span<const\s+RgComputeBinding>\s*\{\s*\}\s*\}',
            table_m.group(2)):
        out[tm.group(1)] = []
    if not out:
        return {}, f"{source} 解析不到任何 shader 表（扫描面为空）"
    return out, None


def _kind_from_cpp_field(cpp_type: str, count: str) -> str:
    if count:
        if count != "2" and count != "4":
            return ""
        if cpp_type in ("int32_t", "int"):
            return "ivec2" if count == "2" else "ivec4"
        if cpp_type == "float":
            return "vec2" if count == "2" else "vec4"
        return ""
    if cpp_type in ("int32_t", "int"):
        return "int32"
    if cpp_type in ("uint32_t", "uint"):
        return "uint32"
    if cpp_type == "float":
        return "float"
    if cpp_type == "bool":
        return "bool"
    return ""


def _parse_push_canonical(push_context_text: str | None,
                          upscale_types_text: str | None
                          ) -> tuple[dict[str, str], str | None]:
    if push_context_text is None:
        return {}, "读不到 push 规范上下文（upscale_push_context.cppm）"
    region = _cpp_region(push_context_text, "pushContext")
    if region is None:
        return {}, "upscale_push_context 缺 @recipe-data.begin/end pushContext 区段"
    canonical: dict[str, str] = {}
    for m in re.finditer(
            r'\{\.name\s*=\s*"([^"]+)"[\s\S]*?\.typeKind\s*=\s*ComputePushFieldKind::(\w+)\}',
            region):
        name, enum = m.group(1), m.group(2)
        kind = _CPP_KIND_TO_JSON.get(enum)
        if kind is None or kind == "other":
            return {}, f"push 规范上下文字段 '{name}' 的 typeKind '{enum}' 非法"
        canonical[name] = kind
    if not canonical:
        return {}, "push 规范上下文解析出 0 条（扫描面为空）"
    if upscale_types_text is None:
        return {}, "读不到 upscale_types.cppm（规范帧常量契约）"
    sm = re.search(r'export\s+struct\s+UpscaleConstants\s*\{', upscale_types_text)
    if sm is None:
        return {}, "upscale_types 里找不到 UpscaleConstants struct"
    end_at = _find_matching_brace(upscale_types_text, sm.end() - 1)
    if end_at < 0:
        return {}, "UpscaleConstants struct 未闭合"
    body = upscale_types_text[sm.end():end_at]
    fields: dict[str, str] = {}
    for line in _strip_cpp_comments(body).splitlines():
        line = line.strip()
        if not line or line.startswith("static_assert"):
            continue
        fm = re.match(r'(int32_t|uint32_t|int|uint|float|bool)\s+(\w+)'
                      r'\s*(?:\[\s*(\d+)\s*\])?', line)
        if fm:
            kind = _kind_from_cpp_field(fm.group(1), fm.group(3) or "")
            if not kind:
                return {}, f"UpscaleConstants 字段 '{fm.group(2)}' 类型无法映射 typeKind"
            fields[fm.group(2)] = kind
    if not fields:
        return {}, "UpscaleConstants 解析出 0 个字段（解析器失效）"
    if set(canonical) != set(fields):
        miss = sorted(set(fields) - set(canonical))
        extra = sorted(set(canonical) - set(fields))
        return {}, (f"push 规范上下文与 UpscaleConstants 字段集不一致"
                    f"（表缺 {miss} / 表多 {extra}）")
    for name, kind in fields.items():
        if canonical[name] != kind:
            return {}, (f"push 规范上下文字段 '{name}' 类型档 {canonical[name]!r} "
                        f"≠ UpscaleConstants 实际类型 {kind!r}")
    return canonical, None


def _check_boundary_registry(ws: list[Warning], tables: list[tuple[str, list, str]],
                             catalog_rel: str, constants: dict[str, str], load_source,
                             counts: dict[str, int]) -> tuple[set[str], dict[str, str]]:
    if not tables:
        ws.append(_recipe_fail(catalog_rel, 0,
                               "解析不到 kBoundaryOps 表或表为空（标记块被删/数据格式变了？）"))
        return set(), {}
    ids: set[str] = set()
    kinds: dict[str, str] = {}
    for table_name, raw, rel in tables:
        if not raw:
            ws.append(_recipe_fail(rel, 0, f"{table_name} 表为空（扫描面为空）"))
            continue
        for i, spec in enumerate(raw):
            if not isinstance(spec, dict):
                ws.append(_recipe_fail(rel, 0, f"{table_name}[{i}] 不是表"))
                continue
            bid = spec.get("id")
            if not isinstance(bid, str) or not bid:
                ws.append(_recipe_fail(rel, 0, f"{table_name}[{i}] 缺 id"))
                continue
            if bid in ids:
                ws.append(_recipe_fail(rel, 0, f"{table_name} id 重复：{bid}"))
                continue
            ids.add(bid)
            for field in ("forwardBehavior", "backwardProxy", "sourceFile", "sourceAnchor"):
                val = spec.get(field)
                if not isinstance(val, str) or not val:
                    ws.append(_recipe_fail(rel, 0,
                                           f"BoundaryOpSpec '{bid}' 的 {field} 为空/非字符串"))
            kind = _recipe_symbol(spec.get("kind"))
            if kind not in _BOUNDARY_KINDS:
                ws.append(_recipe_fail(rel, 0,
                                       f"BoundaryOpSpec '{bid}' 的 kind={kind!r} 不在合法词表"))
            kinds[bid] = kind
            src_file = spec.get("sourceFile") if isinstance(spec.get("sourceFile"), str) else ""
            anchor = spec.get("sourceAnchor") if isinstance(spec.get("sourceAnchor"), str) else ""
            if src_file and anchor:
                src = load_source(src_file)
                if src is None:
                    ws.append(_recipe_fail(src_file, 0,
                                           f"BoundaryOpSpec '{bid}' 的 sourceFile 读不到（锚面空跑）"))
                elif src.count(anchor) == 0:
                    ws.append(Warning(src_file, 0,
                                      _RECIPE_PFX + f"BoundaryOpSpec '{bid}' 的 sourceAnchor 出现 0 次"
                                      f"（锚漂）：{anchor!r}", "warning"))
                else:
                    counts["边界锚"] += 1
    return ids, kinds


def _symbol_list(value) -> list[str]:
    if not isinstance(value, list):
        return []
    return [v for v in value if isinstance(v, str) and v]


def _validate_refs(ws: list[Warning], rel: str, recipe_id: str, field: str, refs,
                   valid: set[str], label: str) -> list[str]:
    if refs is None:
        return []
    if not isinstance(refs, list):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{recipe_id}' 的 {field} 不是数组",
                          "warning"))
        return []
    out: list[str] = []
    seen: set[str] = set()
    for ref in refs:
        if not isinstance(ref, str) or not ref:
            ws.append(_recipe_fail(rel, 0, f"recipe '{recipe_id}' 的 {field} 含空项"))
            continue
        if ref in seen:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{recipe_id}' 的 {field} 重复 '{ref}'",
                              "warning"))
        seen.add(ref)
        if ref not in valid:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{recipe_id}' 的 {field} 引用 '{ref}' "
                              f"不在 {label} 里", "warning"))
        out.append(ref)
    return out


def _check_port(ws, rel, rid, port, constants, views, boundary_ids, manifest_ids,
                counts) -> dict:
    out = {"role": "", "shaderBinding": "", "view": "", "source": "catalogView",
           "direction": "input", "usage": "sampleRead", "phase": "single",
           "edgePolicy": "normal", "phaseRole": "none", "phaseGroup": "none", "kind": "",
           "boundaryOpIds": [], "gradManifestIds": []}
    if not isinstance(port, dict):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的端口不是表", "warning"))
        return out
    edge = port.get("edge")
    if not isinstance(edge, dict):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的端口缺 edge", "warning"))
        return out
    raw_view = edge.get("viewName")
    if not isinstance(raw_view, str) or not raw_view:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的端口 viewName 为空",
                          "warning"))
        return out
    view = constants.get(raw_view, raw_view)
    binding = port.get("shaderBinding")
    if not isinstance(binding, str) or not binding:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的端口缺 shaderBinding",
                          "warning"))
        binding = ""
    role = _recipe_symbol(port.get("role")) or "graphView"
    ext = _recipe_symbol(port.get("externalSlot")) or "none"
    sampler = _recipe_symbol(port.get("samplerRole")) or "none"
    phase = _recipe_symbol(port.get("phase")) or "single"
    edge_policy = _recipe_symbol(port.get("edgePolicy")) or "normal"
    phase_role = _recipe_symbol(port.get("phaseRole")) or "none"
    phase_group = _recipe_symbol(port.get("phaseGroup")) or "none"
    source = _recipe_symbol(port.get("source")) or "catalogView"
    direction = _recipe_symbol(port.get("direction")) or "input"
    usage = _recipe_symbol(port.get("usage")) or "sampleRead"
    kind = _recipe_symbol(edge.get("kind"))
    role_ok = True
    for val, valid, label in ((role, _VALID_ROLES, "role"),
                              (ext, _VALID_EXTERNAL_SLOTS, "externalSlot"),
                              (sampler, _VALID_SAMPLER_ROLES, "samplerRole"),
                              (phase, _VALID_PHASES, "phase"),
                              (edge_policy, _VALID_EDGE_POLICIES, "edgePolicy"),
                              (phase_role, _VALID_PHASE_ROLES, "phaseRole"),
                              (phase_group, _VALID_PHASE_GROUPS, "phaseGroup"),
                              (source, _VALID_SOURCES, "source"),
                              (direction, _VALID_DIRECTIONS, "direction"),
                              (usage, _VALID_USAGES, "usage")):
        if val not in valid:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的端口 {label}={val!r} "
                              "不在合法词表", "warning"))
            role_ok = False
    chain_role = constants.get("kRecipeChainColorInputRole", "chain_color_input")
    sampler_role_name = constants.get("kRecipeSamplerRoleName", "sampler_linear_clamp")
    def usage_dir_ok() -> bool:
        if direction == "output":
            return usage == "storageImageWrite"
        return usage in ("sampleRead", "storageRead")
    def usage_kind_ok() -> bool:
        if kind == "image":
            return usage != "storageRead"
        if kind == "buffer":
            return usage == "storageRead" and direction == "input"
        return False
    if role_ok:
        if role == "graphView":
            if ext != "none" or sampler != "none":
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' graphView 端口不得带 "
                                  "externalSlot/samplerRole", "warning"))
            if not usage_dir_ok() or not usage_kind_ok():
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 端口 "
                                  f"usage/direction/kind 不相容", "warning"))
            phased = phase != "single"
            if phased:
                if (direction != "input" or usage != "sampleRead" or kind != "image"
                        or phase_role == "none" or phase_group == "none"):
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 相位端口必须 "
                                      "image sampleRead 输入且 phaseRole/phaseGroup 非 none",
                                      "warning"))
            elif phase_role != "none" or phase_group != "none":
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 单相端口 "
                                  "phaseRole/phaseGroup 必须 none", "warning"))
            if source == "chainColorInput":
                if view != chain_role or role != "graphView" or kind != "image" \
                        or direction != "input" or usage != "sampleRead" or phased:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 chainColorInput "
                                      "端口必须 image sampleRead 输入、非相位且用角色占位名",
                                      "warning"))
                counts["动态视图"] += 1
            else:
                if view in (chain_role, sampler_role_name):
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 把角色占位名 "
                                      f"'{view}' 当 catalogView 视图名用", "warning"))
                if view not in views:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 引用的视图 "
                                      f"'{view}' 不在 math_view_catalog 里", "warning"))
                else:
                    counts["视图"] += 1
        elif role == "paramBuffer":
            if (kind != "buffer" or direction != "input" or usage != "storageRead"
                    or phase != "single" or phase_role != "none" or phase_group != "none"
                    or source != "catalogView" or ext != "none" or sampler != "none"
                    or view in (chain_role, sampler_role_name)):
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 paramBuffer 端口"
                                  " 语义不符", "warning"))
            if view in views:
                counts["视图"] += 1
            else:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 paramBuffer 视图 "
                                  f"'{view}' 不在 math_view_catalog 里", "warning"))
        elif role == "externalSlot":
            expected = ""
            if ext == "exposure":
                expected = constants.get("kUpscaleDefaultExposureName", "")
            elif ext == "reactivityMask":
                expected = constants.get("kUpscaleDefaultReactivityMaskName", "")
            if (ext == "none" or sampler != "none" or source != "catalogView"
                    or kind != "image" or direction != "input" or usage != "sampleRead"
                    or phase != "single" or phase_role != "none" or phase_group != "none"
                    or not expected or view != expected):
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 externalSlot 端口"
                                  f"（{ext}）语义/视图不符", "warning"))
            if view in views:
                counts["视图"] += 1
            else:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 external 视图 "
                                  f"'{view}' 不在 math_view_catalog 里", "warning"))
        elif role == "sampler":
            if (sampler == "none" or ext != "none" or source != "catalogView"
                    or kind != "image" or direction != "input" or usage != "sampleRead"
                    or phase != "single" or phase_role != "none" or phase_group != "none"
                    or view != sampler_role_name):
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 sampler 端口语义/"
                                  "角色占位名不符", "warning"))
    if edge_policy == "historyDetach":
        if (role != "graphView" or direction != "input" or usage != "sampleRead"
                or kind != "image" or source != "catalogView" or phase == "single"
                or phase_role == "none" or phase_group == "none"
                or ext != "none" or sampler != "none"):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 edgePolicy=historyDetach "
                              "只允许 graphView + input + sampleRead + image 的 catalogView "
                              "相位对", "warning"))
    b_refs = _validate_refs(ws, rel, rid, "boundaryOpIds", port.get("boundaryOpIds"),
                            boundary_ids, "BoundaryOpSpec 注册表")
    g_refs = _validate_refs(ws, rel, rid, "gradManifestIds", port.get("gradManifestIds"),
                            manifest_ids, "upscale_grad_manifest 行")
    out.update({"role": role, "shaderBinding": binding, "view": view, "source": source,
                "direction": direction, "usage": usage, "phase": phase,
                "edgePolicy": edge_policy, "phaseRole": phase_role,
                "phaseGroup": phase_group, "kind": kind,
                "boundaryOpIds": b_refs, "gradManifestIds": g_refs})
    return out


def _parse_pass_states(constants_text: str,
                       constants: dict[str, str] | None = None) -> set[str]:
    """从常量文本提取全部 `k*PassStates{{...}};` 数组里的 pass state 名。

    arrays 涵盖内建 `kComputePassStates` / `kAllPassStates` 与训练扩展
    `kTrainingComputePassStates`（training_pass_states）。数组项支持字符串字面量与常量标识符
    （标识符用 constants map 解析；`RgStateScope::meshPass` 这类非常量标识符忽略）。
    """
    if constants is None:
        constants = _parse_constants(constants_text)
    stripped = _strip_cpp_comments(constants_text)
    states: set[str] = set()
    for m in re.finditer(r'\b(k\w*PassStates)\s*\{\{(.*?)\}\}\s*;', stripped, re.S):
        inner = m.group(2)
        states.update(re.findall(r'"([^"]+)"', inner))
        no_strings = re.sub(r'"(?:[^"\\]|\\.)*"', '""', inner)
        for ident in re.findall(r'\b([A-Za-z_]\w*)\b', no_strings):
            resolved = constants.get(ident)
            if resolved is not None:
                states.add(resolved)
    return states


_VALID_REDUCTION_ROLES = ("loss", "lossReduce", "dparamsReduce")


def _check_loss_reduction_ops(ws: list[Warning], specs: list, rel: str,
                              constants: dict[str, str], pass_states: set[str],
                              load_source, counts: dict[str, int]) -> None:
    """loss/reduction 专用节点声明对账（passState 词表/唯一、role 词表、sourceFile 可读、
    sourceAnchor 出现 ≥1 次）。"""
    if not specs:
        ws.append(_recipe_fail(rel, 0, "lossReductionOps 解析出 0 条（扫描面为空）"))
        return
    seen: set[str] = set()
    for i, spec in enumerate(specs):
        if not isinstance(spec, dict):
            ws.append(_recipe_fail(rel, 0, f"lossReductionOps[{i}] 不是表"))
            continue
        raw_pass = spec.get("passState")
        pass_state = ""
        if not isinstance(raw_pass, str) or not raw_pass:
            ws.append(_recipe_fail(rel, 0, f"lossReductionOps[{i}] 缺 passState"))
        else:
            pass_state = constants.get(raw_pass, raw_pass)
            if pass_state not in pass_states:
                ws.append(_recipe_fail(rel, 0, f"lossReductionOps[{i}] passState="
                                       f"{pass_state!r} 不在 pass state 词表"))
            if pass_state in seen:
                ws.append(_recipe_fail(rel, 0,
                                       f"lossReductionOps passState 重复：{pass_state}"))
            seen.add(pass_state)
        for field in ("sourceFile", "sourceAnchor", "note"):
            val = spec.get(field)
            if not isinstance(val, str) or not val:
                ws.append(_recipe_fail(rel, 0,
                                       f"lossReductionOps[{i}] 的 {field} 为空/非字符串"))
        role = _recipe_symbol(spec.get("role"))
        if role not in _VALID_REDUCTION_ROLES:
            ws.append(_recipe_fail(rel, 0,
                                   f"lossReductionOps[{i}] role={role!r} 不在合法词表"))
        src_file = spec.get("sourceFile") if isinstance(spec.get("sourceFile"), str) else ""
        anchor = spec.get("sourceAnchor") if isinstance(spec.get("sourceAnchor"), str) else ""
        if src_file and anchor:
            src = load_source(src_file)
            if src is None:
                ws.append(_recipe_fail(src_file, 0,
                                       f"lossReductionOps '{pass_state or i}' 的 sourceFile 读不到"))
            elif src.count(anchor) == 0:
                ws.append(Warning(src_file, 0, _RECIPE_PFX + f"lossReductionOps "
                                  f"'{pass_state or i}' 的 sourceAnchor 出现 0 次（锚漂）："
                                  f"{anchor!r}", "warning"))
            else:
                counts["loss/reduction锚"] += 1
        counts["loss/reduction"] += 1


def _check_op_adjoint_wiring(ws: list[Warning], decls: list, decl_rels: list[str],
                             ops: dict[str, dict], math_ops_rel: str) -> None:
    """op 级 adjointEntry ↔ recipe wrapperEntry 对账（薄包装如实建模；多 op 共享合法；
    带 adjointEntry 的 op 无 recipe 引用 = 孤儿）。"""
    covered: set[str] = set()
    for decl, rel in zip(decls, decl_rels):
        if not isinstance(decl, dict) or not isinstance(decl.get("recipe"), dict):
            continue
        recipe = decl["recipe"]
        rid = recipe.get("id") if isinstance(recipe.get("id"), str) else ""
        mode = _recipe_symbol(recipe.get("mode")) or "autogradFunction"
        adj = recipe.get("adjoint") if isinstance(recipe.get("adjoint"), dict) else {}
        kind = _recipe_symbol(adj.get("kind"))
        wrapper = adj.get("wrapperEntry") if isinstance(adj.get("wrapperEntry"), str) else ""
        ops_raw = recipe.get("ops")
        if not isinstance(ops_raw, list):
            continue
        for op in ops_raw:
            if not isinstance(op, dict):
                continue
            name = op.get("name")
            if not isinstance(name, str) or not name:
                continue
            meta = ops.get(name)
            if not isinstance(meta, dict):
                continue
            entry = meta.get("adjointEntry") if isinstance(meta.get("adjointEntry"), str) else ""
            if not entry:
                continue
            covered.add(name)
            if mode != "autogradFunction" or kind != "autoBwdThinWrapper":
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 引用带 adjointEntry "
                                  f"'{entry}' 的 mathOp '{name}' 但 recipe 不是 "
                                  "autogradFunction + autoBwdThinWrapper", "warning"))
            elif entry != wrapper:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 mathOp '{name}' "
                                  f"adjointEntry '{entry}' ≠ adjoint.wrapperEntry '{wrapper}'",
                                  "warning"))
    for name, meta in ops.items():
        if not isinstance(meta, dict):
            continue
        entry = meta.get("adjointEntry") if isinstance(meta.get("adjointEntry"), str) else ""
        if entry and name not in covered:
            ws.append(Warning(math_ops_rel, 0, _RECIPE_PFX + f"mathOp '{name}' 带 adjointEntry "
                              f"'{entry}' 但未被任何 recipe 引用（孤儿）", "warning"))


def _check_op(ws, rel, rid, op, constants, ops, boundary_ids, manifest_ids, param_names,
              load_source) -> dict:
    out = {"name": "", "boundaryOpIds": [], "gradManifestIds": [], "paramRefs": []}
    if not isinstance(op, dict):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 op 不是表", "warning"))
        return out
    name = op.get("name")
    if not isinstance(name, str) or not name:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 op 缺 name", "warning"))
        return out
    out["name"] = name
    b_refs = _validate_refs(ws, rel, rid, "op.boundaryOpIds", op.get("boundaryOpIds"),
                            boundary_ids, "BoundaryOpSpec 注册表")
    g_refs = _validate_refs(ws, rel, rid, "op.gradManifestIds", op.get("gradManifestIds"),
                            manifest_ids, "upscale_grad_manifest 行")
    p_refs = _validate_refs(ws, rel, rid, "op.paramRefs", op.get("paramRefs"),
                            param_names, "参数注册表")
    out.update({"boundaryOpIds": b_refs, "gradManifestIds": g_refs, "paramRefs": p_refs})
    op_meta = ops.get(name)
    if op_meta is None:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 引用的 mathOp '{name}' "
                          "不在 math_ops.json 里", "warning"))
        return out
    requires_entry = op_meta.get("diff") in ("manualAdjoint", "autoBwdThinWrapper")
    if requires_entry and not op_meta.get("adjointEntry"):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"mathOp '{name}' "
                          f"{op_meta.get('diff')} 缺导数入口 (adjointEntry 为空)", "warning"))
    if not requires_entry and op_meta.get("adjointEntry"):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"mathOp '{name}' diff={op_meta.get('diff')!r} "
                          "但 adjointEntry 非空", "warning"))
    module = op_meta.get("sourceModule") if isinstance(op_meta.get("sourceModule"), str) else ""
    anchor = op_meta.get("sourceAnchor") if isinstance(op_meta.get("sourceAnchor"), str) else ""
    if module and anchor:
        src = load_source(module)
        if src is None:
            ws.append(_recipe_fail(module, 0,
                                   f"recipe '{rid}' 引用的 mathOp '{name}' 的 sourceModule "
                                   "读不到（锚面空跑）"))
        elif src.count(anchor) == 0:
            ws.append(Warning(module, 0,
                              _RECIPE_PFX + f"recipe '{rid}' 引用的 mathOp '{name}' "
                              f"sourceAnchor 出现 0 次（签名/锚漂）：{anchor!r}", "warning"))
    for ob in op_meta.get("boundaryOpIds", []) if isinstance(op_meta.get("boundaryOpIds"), list) else []:
        if ob not in boundary_ids:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"mathOp '{name}' 的 boundaryOpId '{ob}' "
                              "不在 BoundaryOpSpec 注册表里", "warning"))
    return out


def _check_phase_coverage(ws, rel, rid, ports: list[dict]) -> None:
    seen_bindings: dict[str, list[int]] = {}
    for idx, p in enumerate(ports):
        b = p["shaderBinding"]
        if b:
            seen_bindings.setdefault(b, []).append(idx)
    seen_prefixes: set[str] = set()
    for binding, idxs in seen_bindings.items():
        if len(idxs) == 1:
            p = ports[idxs[0]]
            if p["phase"] != "single" or p["phaseRole"] != "none" \
                    or p["phaseGroup"] != "none":
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shaderBinding "
                                  f"'{binding}' 单端口却是相位端口（相位族必须成对）",
                                  "warning"))
            continue
        if len(idxs) != 2 or idxs[1] != idxs[0] + 1:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shaderBinding "
                              f"'{binding}' 重复覆盖（只能单端口或紧邻相位对）", "warning"))
            continue
        a, b = ports[idxs[0]], ports[idxs[1]]
        if a["phase"] != "phaseA" or b["phase"] != "phaseB":
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shaderBinding "
                              f"'{binding}' 重复覆盖（必须单端口或紧邻 phaseA/phaseB 相位对）",
                              "warning"))
            continue
        if (a["phaseRole"] == "none" or a["phaseRole"] != b["phaseRole"]
                or a["phaseGroup"] == "none" or a["phaseGroup"] != b["phaseGroup"]):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的相位对 '{binding}' "
                              "phaseRole/phaseGroup 必须相同非 none", "warning"))
            continue
        if a["edgePolicy"] != b["edgePolicy"]:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的相位对 '{binding}' "
                              f"edgePolicy 必须两端一致（{a['edgePolicy']} vs {b['edgePolicy']}）",
                              "warning"))
            continue
        va, vb = a["view"], b["view"]
        if not (va.endswith("_1") and vb.endswith("_2") and va[:-1] == vb[:-1]):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 相位别名族不配对："
                              f"{va} ↔ {vb}（需 *_1 / *_2 同族紧邻）", "warning"))
        else:
            prefix = va[:-1]
            if prefix in seen_prefixes:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 相位别名同族"
                                  f"出现两对：{prefix}*", "warning"))
            seen_prefixes.add(prefix)


def _history_policy_boundary_refs(ws, rel, rid, ports: list[dict],
                                  boundary_kinds: dict[str, str]) -> list[str]:
    """historyDetach 相位对（phaseA 端口挂边界）→ 该对的 historyDetach 边界引用。"""
    refs: list[str] = []
    for p in ports:
        if p["edgePolicy"] != "historyDetach" or p["phase"] != "phaseA":
            continue
        hist = [bid for bid in p["boundaryOpIds"]
                if boundary_kinds.get(bid) == "historyDetach"]
        if not hist:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 historyDetach 相位对 "
                              f"'{p['shaderBinding']}' 必须引用一条 kind=historyDetach 的边界",
                              "warning"))
        refs.extend(hist)
    return refs


def _check_recipe(ws, rel, decl, constants, views, ops, boundary_ids, manifest_ids,
                  param_registry_text, param_names, load_source, seen_ids, counts,
                  metadata: dict, bindings_map: dict, canonical_push: dict,
                  boundary_kinds: dict[str, str]) -> dict | None:
    if not isinstance(decl, dict) or not isinstance(decl.get("recipe"), dict):
        ws.append(_recipe_fail(rel, 0, "kRecipeDecls 项缺 recipe 表"))
        return None
    recipe = decl["recipe"]
    rid = recipe.get("id")
    if not isinstance(rid, str) or not rid:
        ws.append(_recipe_fail(rel, 0, "recipe 缺 id"))
        return None
    if rid in seen_ids:
        ws.append(_recipe_fail(rel, 0, f"recipe id 重复：{rid}"))
    seen_ids.add(rid)
    counts["recipes"] += 1
    fwd_raw = recipe.get("forwardPassState")
    if not isinstance(fwd_raw, str) or not fwd_raw:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 缺 forwardPassState", "warning"))
        fwd_raw = ""
    elif fwd_raw not in constants and fwd_raw not in views:
        ws.append(_recipe_fail(rel, 0,
                               f"recipe '{rid}' 的 forwardPassState={fwd_raw!r} 无法解析成契约常量"))
    fwd_state = constants.get(fwd_raw, fwd_raw)
    mode = _recipe_symbol(recipe.get("mode")) or "autogradFunction"
    if mode not in ("composed", "autogradFunction"):
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' mode={mode!r} 非法", "warning"))
    primary = recipe.get("primaryOutputBinding")
    if not isinstance(primary, str) or not primary:
        primary = ""
    ports_raw = recipe.get("ports")
    ports: list[dict] = []
    history_boundary_refs: list[str] = []
    if not isinstance(ports_raw, list) or not ports_raw:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 ports 为空", "warning"))
    else:
        for p in ports_raw:
            ports.append(_check_port(ws, rel, rid, p, constants, views, boundary_ids,
                                     manifest_ids, counts))
        _check_phase_coverage(ws, rel, rid, ports)
        history_boundary_refs = _history_policy_boundary_refs(ws, rel, rid, ports,
                                                              boundary_kinds)
        if primary:
            hits = [i for i, p in enumerate(ports) if p["direction"] == "output"
                    and p["shaderBinding"] == primary]
            if len(hits) != 1:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 缺主输出："
                                  f"primaryOutputBinding '{primary}' 未唯一命中输出端口",
                                  "warning"))
            elif ports[hits[0]]["phase"] != "single":
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 主输出 '{primary}' "
                                  "不得是相位端口", "warning"))
        else:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 缺主输出标注"
                              "（primaryOutputBinding 为空）", "warning"))
    ops_raw = recipe.get("ops")
    op_infos: list[dict] = []
    seen_ops: set[str] = set()
    if not isinstance(ops_raw, list) or not ops_raw:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 ops 为空", "warning"))
    else:
        for op in ops_raw:
            info = _check_op(ws, rel, rid, op, constants, ops, boundary_ids, manifest_ids,
                             param_names, load_source)
            if info["name"]:
                if info["name"] in seen_ops:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 重复引用 mathOp "
                                      f"'{info['name']}'", "warning"))
                seen_ops.add(info["name"])
                counts["ops"] += 1
                op_meta = ops.get(info["name"])
                if isinstance(op_meta, dict) and op_meta.get("passState") != fwd_state:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 "
                                      f"forwardPassState '{fwd_state}' 与 mathOp "
                                      f"'{info['name']}' 的 passState "
                                      f"'{op_meta.get('passState')}' 不一致", "warning"))
            op_infos.append(info)
    adj = recipe.get("adjoint")
    b_union = sorted({x for p in ports for x in p["boundaryOpIds"]}
                     | {x for o in op_infos for x in o["boundaryOpIds"]})
    g_union = sorted({x for p in ports for x in p["gradManifestIds"]}
                     | {x for o in op_infos for x in o["gradManifestIds"]})
    p_union = sorted({x for o in op_infos for x in o["paramRefs"]})
    if not b_union:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的边界归属并集为空", "warning"))
    if not g_union:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的梯度行归属并集为空",
                          "warning"))
    counts["边界"] += len(b_union)
    counts["梯度行"] += len(g_union)
    counts["参数"] += len(p_union)
    for o in op_infos:
        op_meta = ops.get(o["name"])
        if isinstance(op_meta, dict):
            for ob in op_meta.get("boundaryOpIds", []) if isinstance(
                    op_meta.get("boundaryOpIds"), list) else []:
                if ob not in b_union:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"mathOp '{o['name']}' 的边界 "
                                      f"'{ob}' 未被 recipe '{rid}' 的 op/端口归属覆盖",
                                      "warning"))
    for ref in p_union:
        pat = re.compile(r'\{\s*"' + re.escape(ref)
                         + r'"\s*,\s*\{([^}]*)\}\s*,\s*\{([^}]*)\}')
        hit = pat.search(param_registry_text)
        if hit is None:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的参数 '{ref}' 在 "
                              "upscale_param_registry 的反向完备性表里找不到", "warning"))
            continue
        # 符号别名（同一 state 常量名在契约与训练自持模块各有一枚）按解析后的字符串值比较。
        def _resolved_group(raw: str) -> set[str]:
            return {constants.get(tok.strip(), tok.strip())
                    for tok in raw.split(",") if tok.strip()}
        fwd_group = _resolved_group(hit.group(1))
        adj_group = _resolved_group(hit.group(2))
        if constants.get(fwd_raw, fwd_raw) not in fwd_group:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"参数 '{ref}' 的 forwardPasses 不含 recipe "
                              f"forwardPassState {fwd_raw}", "warning"))
        adj_raw = ""
        if isinstance(adj, dict) and isinstance(adj.get("adjointPassState"), str):
            adj_raw = adj["adjointPassState"]
        if constants.get(adj_raw, adj_raw) not in adj_group:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"参数 '{ref}' 的 adjointPasses 不含 recipe "
                              f"adjointPassState {adj_raw}", "warning"))

    adj_state = ""
    adj_wrapper = ""
    adj_entry = ""
    source_module = ""
    if not isinstance(adj, dict):
        ws.append(_recipe_fail(rel, 0, f"recipe '{rid}' 缺 adjoint 声明"))
    else:
        kind = _recipe_symbol(adj.get("kind"))
        adj_entry = adj.get("entry", "") if isinstance(adj.get("entry"), str) else ""
        adj_wrapper = adj.get("wrapperEntry", "") if isinstance(adj.get("wrapperEntry"), str) else ""
        module = adj.get("sourceModule", "") if isinstance(adj.get("sourceModule"), str) else ""
        note = adj.get("note", "") if isinstance(adj.get("note"), str) else ""
        raw_adj = adj.get("adjointPassState")
        if not isinstance(raw_adj, str) or not raw_adj:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 "
                              "adjoint.adjointPassState 为空", "warning"))
        elif raw_adj not in constants and raw_adj not in views:
            ws.append(_recipe_fail(rel, 0, f"recipe '{rid}' 的 adjointPassState={raw_adj!r} "
                                   "无法解析成契约常量"))
        else:
            adj_state = constants.get(raw_adj, raw_adj)
        source_module = module
        if kind not in ("autoBwdThinWrapper", "manualEntry", "nonDiff"):
            ws.append(_recipe_fail(rel, 0, f"recipe '{rid}' 的 adjoint kind={kind!r} 非法"))
        if not module:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 adjoint.sourceModule 为空",
                              "warning"))
        if not note:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 adjoint.note 为空",
                              "warning"))
        ok_entry = bool(adj_entry)
        ok_wrapper = bool(adj_wrapper)
        if kind == "manualEntry" and (not ok_entry or ok_wrapper):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' manualEntry 缺导数入口："
                              "要求 entry 非空且 wrapperEntry 为空", "warning"))
        elif kind == "autoBwdThinWrapper" and (ok_entry or not ok_wrapper):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' autoBwdThinWrapper 缺导数"
                              "入口：要求 wrapperEntry 非空且 entry 为空", "warning"))
        elif kind == "nonDiff" and (ok_entry or ok_wrapper):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' nonDiff 档 "
                              "entry/wrapperEntry 必须为空", "warning"))
        symbol = adj_entry if kind == "manualEntry" else (
            adj_wrapper if kind == "autoBwdThinWrapper" else "")
        if module:
            src = load_source(module)
            if src is None:
                ws.append(_recipe_fail(module, 0,
                                       f"recipe '{rid}' 的 adjoint.sourceModule 读不到"))
            elif symbol and src.count(symbol) == 0:
                ws.append(Warning(module, 0,
                                  _RECIPE_PFX + f"recipe '{rid}' 的伴随入口 '{symbol}' 在 "
                                  f"{module} 里出现 0 次（入口漂移？）", "warning"))

    shader_key = source_module.rsplit("/", 1)[-1] if source_module else ""
    meta = metadata.get(shader_key) if shader_key else None
    if shader_key and meta is None:
        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的伴随 shader "
                          f"'{shader_key}' 不在反射执行元数据里", "warning"))
    elif meta is not None:
        counts["入口"] += 1
        stage = meta.get("stage")
        entry = meta.get("entry")
        if not isinstance(entry, str) or not entry:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的反射元数据缺入口名",
                              "warning"))
        if stage != "compute" or not meta.get("hasThreadGroup"):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shader "
                              f"'{shader_key}' 非 compute 或反射不到 [numthreads]（workgroup 漂移）",
                              "warning"))
        tg = meta.get("threadGroup")
        if not (isinstance(tg, list) and len(tg) == 3
                and all(isinstance(x, int) and x >= 1 for x in tg)):
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的反射 workgroup 非法",
                              "warning"))
        else:
            counts["workgroup"] += 1
            if source_module:
                src = load_source(source_module)
                if src is not None:
                    nm = re.search(r'\[numthreads\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)\s*\]',
                                   src)
                    if nm is None:
                        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shader "
                                          "源码缺 [numthreads]（workgroup 漂移）", "warning"))
                    elif tuple(int(x) for x in nm.groups()) != tuple(tg):
                        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 workgroup "
                                          f"漂移：反射 {tg} ≠ 源码 [numthreads("
                                          f"{','.join(nm.groups())})]", "warning"))
                    if isinstance(entry, str) and entry and not re.search(
                            r'\bvoid\s+' + re.escape(entry) + r'\s*\(', src):
                        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的反射入口 "
                                          f"'{entry}' 不在源码里", "warning"))
        for pf in meta.get("pushFields", []):
            if not isinstance(pf, dict):
                continue
            counts["push字段"] += 1
            name = pf.get("name")
            kind = pf.get("typeKind")
            if not isinstance(name, str) or not isinstance(kind, str):
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 push 字段表项残缺",
                                  "warning"))
                continue
            if name in _DISPATCH_PUSH_FIELDS:
                if kind != "uint32":
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' push 字段 "
                                      f"'{name}' 类型不符（期望 uint32，实得 {kind}）",
                                      "warning"))
            elif name not in canonical_push:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' push 字段 '{name}' "
                                  "在规范帧常量上下文里找不到", "warning"))
            elif canonical_push[name] != kind:
                ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' push 字段 '{name}' "
                                  f"类型不符（规范 {canonical_push[name]}，反射 {kind}）",
                                  "warning"))
        gen = bindings_map.get(shader_key) if shader_key else None
        if shader_key and gen is None:
            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shader '{shader_key}' "
                              "不在 compute_bindings_generated", "warning"))
        elif gen is not None:
            gen_by_name = {b["name"]: b for b in gen}
            port_by_binding: dict[str, list[dict]] = {}
            for p in ports:
                if p["shaderBinding"]:
                    port_by_binding.setdefault(p["shaderBinding"], []).append(p)
            for gb in gen:
                if gb["name"] not in port_by_binding:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的 shader binding "
                                      f"'{gb['name']}' 未被端口覆盖（缺 binding）", "warning"))
            for binding, group in port_by_binding.items():
                if binding not in gen_by_name:
                    ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 的端口 "
                                      f"shaderBinding '{binding}' 不在 shader 反射 binding 表"
                                      "（多余 binding）", "warning"))
                    continue
                gb = gen_by_name[binding]
                for p in group:
                    if p["role"] == "sampler":
                        if gb["writable"] or gb["readable"]:
                            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' sampler "
                                              f"binding '{binding}' 读写方向不符", "warning"))
                    elif p["direction"] == "output":
                        if not gb["writable"]:
                            ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 输出 "
                                              f"binding '{binding}' 反射不可写", "warning"))
                    elif gb["writable"] or not gb["readable"]:
                        ws.append(Warning(rel, 0, _RECIPE_PFX + f"recipe '{rid}' 输入 "
                                          f"binding '{binding}' 反射方向不符", "warning"))
    edges = []
    for p in ports:
        if p["direction"] == "input" and p["role"] in ("graphView", "paramBuffer") \
                and p["source"] != "chainColorInput" and p["view"]:
            edges.append((p["view"], "input"))
        elif p["direction"] == "output" and p["role"] in ("graphView", "paramBuffer") \
                and p["view"]:
            edges.append((p["view"], "output"))
    return {"id": rid, "adjoint": adj_state, "forward": fwd_state,
            "adjointPassState": adj_state, "edges": edges,
            "historyBoundaryRefs": history_boundary_refs}


def _reconcile_recipes(
        catalog_texts, math_ops_text: str | None, manifest_text: str | None,
        view_catalog_text: str | None, constants_text: str | None,
        param_registry_text: str | None,
        load_source: Callable[[str], str | None],
        catalog_rels=None,
        math_ops_rel: str = MATH_OPS_JSON,
        manifest_rel: str = UPSCALE_GRAD_MANIFEST,
        view_catalog_rel: str = "kdx/scene/math/math_view_catalog_impl.cppm",
        constants_rel: str = "kdx/scene/render_graph/render_graph_contracts.cppm",
        param_registry_rel: str = "kdx/base/upscale_training/upscale_param_registry_impl.cppm",
        exec_metadata_text: str | None = None,
        bindings_text: str | None = None,
        push_context_text: str | None = None,
        upscale_types_text: str | None = None,
        exec_metadata_rel: str = MATH_RECIPE_EXEC_METADATA_JSON,
        bindings_rel: str = MATH_RECIPE_COMPUTE_BINDINGS_CPPM,
        push_context_rel: str = UPSCALE_PUSH_CONTEXT_CPPM,
        additional_exec_metadata: list[tuple[str | None, str]] | None = None,
        additional_bindings: list[tuple[str | None, str]] | None = None,
) -> tuple[list[Warning], dict[str, int]]:
    ws: list[Warning] = []
    counts = {"recipes": 0, "ops": 0, "视图": 0, "动态视图": 0, "边界": 0, "边界锚": 0,
              "梯度行": 0, "参数": 0, "push字段": 0, "入口": 0, "workgroup": 0,
              "loss/reduction": 0, "loss/reduction锚": 0}
    if isinstance(catalog_texts, str) or catalog_texts is None:
        catalog_texts = [catalog_texts]
    if isinstance(catalog_rels, str) or catalog_rels is None:
        catalog_rels = [catalog_rels]
    catalog_texts = list(catalog_texts)
    catalog_rels = list(catalog_rels) + [f"<catalog{i}>" for i in
                                         range(len(catalog_rels), len(catalog_texts))]
    default_rel = catalog_rels[0]
    if all(t is None for t in catalog_texts):
        return [_recipe_fail(default_rel, 0,
                             f"读不到 recipe 目录（{default_rel}）——本次未做任何对账")], counts
    if constants_text is None:
        return [_recipe_fail(constants_rel, 0,
                             f"读不到契约常量文件（{constants_rel}）——本次未做任何对账")], counts
    constants = _parse_constants(constants_text)
    if not constants:
        return [_recipe_fail(constants_rel, 0,
                             "契约常量解析出 0 条（解析器失效）——本次未做任何对账")], counts
    pass_states = _parse_pass_states(constants_text, constants)
    if not pass_states:
        ws.append(_recipe_fail(constants_rel, 0,
                               "pass state 词表解析出 0 条（解析器失效）"))
    if view_catalog_text is None:
        return [_recipe_fail(view_catalog_rel, 0,
                             f"读不到视图目录（{view_catalog_rel}）——本次未做任何对账")], counts
    views, view_errors = _parse_view_catalog(view_catalog_text, constants)
    for err in view_errors:
        ws.append(_recipe_fail(view_catalog_rel, 0, err))
    if not views:
        return [_recipe_fail(view_catalog_rel, 0,
                             "视图目录解析出 0 个 viewName（扫描面为空）"
                             "——本次未做任何对账")], counts
    metadata, meta_err = _parse_exec_metadata(exec_metadata_text)
    if meta_err:
        ws.append(_recipe_fail(exec_metadata_rel, 0, meta_err))
    for extra_text, extra_rel in (additional_exec_metadata or []):
        extra_meta, extra_err = _parse_exec_metadata(extra_text, Path(extra_rel).name)
        if extra_err:
            ws.append(_recipe_fail(extra_rel, 0, extra_err))
            continue
        for key, value in extra_meta.items():
            if key in metadata:
                ws.append(_recipe_fail(extra_rel, 0,
                                       f"反射执行元数据 shader 键在多个来源重复：{key}"))
                continue
            metadata[key] = value
    bindings_map, bind_err = _parse_compute_bindings(bindings_text)
    if bind_err:
        ws.append(_recipe_fail(bindings_rel, 0, bind_err))
    for extra_text, extra_rel in (additional_bindings or []):
        source = Path(extra_rel).stem
        extra_bindings, extra_err = _parse_compute_bindings(extra_text, source)
        if extra_err:
            ws.append(_recipe_fail(extra_rel, 0, extra_err))
            continue
        for key, value in extra_bindings.items():
            if key in bindings_map:
                ws.append(_recipe_fail(extra_rel, 0,
                                       f"compute binding 表 shader 键在多个来源重复：{key}"))
                continue
            bindings_map[key] = value
    canonical_push, push_err = _parse_push_canonical(push_context_text, upscale_types_text)
    if push_err:
        ws.append(_recipe_fail(push_context_rel, 0, push_err))
    if math_ops_text is None:
        ws.append(_recipe_fail(math_ops_rel, 0,
                               f"读不到 math_ops.json（{math_ops_rel}）——op 对账面空跑"))
        ops: dict[str, dict] = {}
    else:
        ops, op_err = _parse_math_ops(math_ops_text)
        if op_err:
            ws.append(_recipe_fail(math_ops_rel, 0, op_err + "——op 对账面空跑"))
    if manifest_text is None:
        ws.append(_recipe_fail(manifest_rel, 0,
                               f"读不到固定梯度 manifest（{manifest_rel}）——行对账面空跑"))
        manifest_ids: set[str] = set()
    else:
        manifest_ids, _manifest_pass, man_err = _parse_manifest_rows(manifest_text)
        if man_err:
            ws.append(_recipe_fail(manifest_rel, 0, man_err + "——行对账面空跑"))
    if param_registry_text is None:
        ws.append(_recipe_fail(param_registry_rel, 0,
                               f"读不到参数注册表（{param_registry_rel}）——参数对账面空跑"))
        param_names: set[str] = set()
    else:
        param_names = set(re.findall(r'\bp[123]\(\s*"([^"]+)"', param_registry_text))
        if not param_names:
            ws.append(_recipe_fail(param_registry_rel, 0,
                                   "参数注册表解析出 0 个参数名（扫描面为空）"
                                   "——参数对账面空跑"))
    raw_env: dict = {}
    array_rel: dict[str, str] = {}
    boundary_region_found = False
    recipe_region_found = False
    loss_reduction_region_found = False

    def _merge_region(raw: dict, rel: str) -> None:
        for name, value in raw.items():
            if name in raw_env:
                ws.append(_recipe_fail(rel, 0,
                                       f"常量表 {name} 在 recipe 目录文件间重名（数组名必须"
                                       "全局唯一）"))
                continue
            raw_env[name] = value
            array_rel[name] = rel

    for text, rel in zip(catalog_texts, catalog_rels):
        if text is None:
            ws.append(_recipe_fail(rel, 0,
                                   f"读不到 recipe 目录（{rel}）——本次未做任何对账"))
            continue
        for tag in ("boundaryOps", "recipes"):
            region = _cpp_region(text, tag)
            if region is None:
                ws.append(_recipe_fail(rel, 0,
                                       f"找不到 // @recipe-data.begin/end {tag} 区段（标记被删？）"))
                continue
            if tag == "boundaryOps":
                boundary_region_found = True
            else:
                recipe_region_found = True
            raw, err = _parse_cpp_array_decls_raw(region)
            if err:
                ws.append(_recipe_fail(rel, 0, err))
                continue
            _merge_region(raw, rel)
        lr_region = _cpp_region(text, "lossReductionOps")
        if lr_region is not None:
            loss_reduction_region_found = True
            raw, err = _parse_cpp_array_decls_raw(lr_region)
            if err:
                ws.append(_recipe_fail(rel, 0, err))
            else:
                _merge_region(raw, rel)
    if not loss_reduction_region_found:
        ws.append(_recipe_fail(default_rel, 0,
                               "找不到 // @recipe-data.begin/end lossReductionOps 区段"
                               "（标记被删？）"))
    env = {k: _resolve_env(v, raw_env) for k, v in raw_env.items()}
    if loss_reduction_region_found:
        reduction_specs: list = []
        reduction_rel = default_rel
        for k, v in env.items():
            if k.endswith("LossReductionOps") and isinstance(v, list):
                reduction_specs.extend(v)
                reduction_rel = array_rel.get(k, default_rel)
        _check_loss_reduction_ops(ws, reduction_specs, reduction_rel, constants, pass_states,
                                  load_source, counts)
    boundary_ids: set[str] = set()
    boundary_kinds: dict[str, str] = {}
    if boundary_region_found:
        boundary_tables = [(k, v, array_rel.get(k, default_rel)) for k, v in env.items()
                           if k.endswith("BoundaryOps") and isinstance(v, list)]
        if boundary_tables:
            boundary_ids, boundary_kinds = _check_boundary_registry(
                ws, boundary_tables, default_rel, constants, load_source, counts)
            if not boundary_ids:
                ws.append(_recipe_fail(default_rel, 0,
                                       "BoundaryOpSpec 注册表解析出 0 条（扫描面为空）"))
    if not recipe_region_found:
        return ws, counts
    recipe_arrays = [(k, v, array_rel.get(k, default_rel)) for k, v in env.items()
                     if k.endswith("RecipeDecls")]
    decls: list = []
    decl_rels: list[str] = []
    for _name, value, rel in recipe_arrays:
        if isinstance(value, list):
            decls.extend(value)
            decl_rels.extend([rel] * len(value))
    if not decls:
        ws.append(_recipe_fail(default_rel, 0,
                               "解析不到 kRecipeDecls 表或表为空（扫描面为空）"))
        return ws, counts
    seen_ids: set[str] = set()
    used_boundary_refs: set[str] = set()
    infos: list[dict] = []
    for decl, rel in zip(decls, decl_rels):
        info = _check_recipe(ws, rel, decl, constants, views, ops, boundary_ids, manifest_ids,
                             param_registry_text or "", param_names, load_source, seen_ids,
                             counts, metadata, bindings_map, canonical_push, boundary_kinds)
        if info is not None:
            infos.append(info)
    _check_op_adjoint_wiring(ws, decls, decl_rels, ops, math_ops_rel)
    used_history_boundary_refs: set[str] = set()
    for info in infos:
        used_history_boundary_refs.update(info.get("historyBoundaryRefs", []))
    for bid, kind in sorted(boundary_kinds.items()):
        if kind == "historyDetach" and bid not in used_history_boundary_refs:
            ws.append(Warning(default_rel, 0, _RECIPE_PFX + f"BoundaryOpSpec '{bid}'（kind="
                              "historyDetach）未被任何 historyDetach 策略端口引用", "warning"))
    for decl in decls:
        if isinstance(decl, dict) and isinstance(decl.get("recipe"), dict):
            recipe = decl["recipe"]
            for key in ("ports", "ops"):
                items = recipe.get(key)
                if isinstance(items, list):
                    for item in items:
                        if isinstance(item, dict):
                            for bid in item.get("boundaryOpIds", []) if isinstance(
                                    item.get("boundaryOpIds"), list) else []:
                                if isinstance(bid, str):
                                    used_boundary_refs.add(bid)
    for bid in sorted(boundary_ids - used_boundary_refs):
        ws.append(Warning(default_rel, 0, _RECIPE_PFX + f"BoundaryOpSpec '{bid}' 未被任何 "
                          "recipe 的 op/端口引用（孤儿边界声明）", "warning"))
    by_adjoint: dict[str, str] = {}
    for info in infos:
        adj = info["adjoint"]
        if adj in by_adjoint:
            ws.append(_recipe_fail(default_rel, 0,
                                   f"recipe '{info['id']}' 与 '{by_adjoint[adj]}' 声明了同一伴随 "
                                   f"pass '{adj}'（adjointPassState 必须唯一）"))
        elif adj:
            by_adjoint[adj] = info["id"]
    producer: dict[str, list[str]] = {}
    for info in infos:
        for view, direction in info["edges"]:
            if direction == "output":
                producer.setdefault(view, []).append(info["id"])
    graph: dict[str, set[str]] = {info["id"]: set() for info in infos}
    for info in infos:
        for view, direction in info["edges"]:
            if direction != "input":
                continue
            for pid in producer.get(view, []):
                if pid != info["id"]:
                    graph[info["id"]].add(pid)
    color: dict[str, int] = {}
    reported_cycles: set[frozenset] = set()
    def _visit(node: str, stack: list[str]) -> None:
        state = color.get(node, 0)
        if state == 1:
            cycle = stack[stack.index(node):] + [node]
            key = frozenset(cycle)
            if key not in reported_cycles:
                reported_cycles.add(key)
                ws.append(_recipe_fail(default_rel, 0,
                                       "recipe 端口依赖成环：" + " → ".join(cycle)))
            return
        if state == 2:
            return
        color[node] = 1
        for child in sorted(graph.get(node, ())):
            _visit(child, stack + [node])
        color[node] = 2
    for rid in sorted(graph):
        _visit(rid, [])
    return ws, counts


# ─── recipe 正反锚自检（第一条必须是阳性对照；合成输入直接喂 `_reconcile_recipes` 本体）────

_ANCHOR_RECIPE_CATALOG_REL = "kdx/scene/probe_recipe_catalog.cppm"
_ANCHOR_RECIPE_OPS_REL = "kdx/generated/probe_math_ops.json"
_ANCHOR_RECIPE_MANIFEST_REL = "kdx/probe_grad_manifest.lua"
_ANCHOR_RECIPE_VIEW_REL = "kdx/scene/probe_view_catalog.cppm"
_ANCHOR_RECIPE_CONST_REL = "kdx/scene/probe_contracts.cppm"
_ANCHOR_RECIPE_PARAM_REL = "kdx/base/probe_param_registry_impl.cppm"
_ANCHOR_RECIPE_META_REL = "kdx/generated/probe_exec_metadata.json"
_ANCHOR_RECIPE_BINDINGS_REL = "kdx/generated/probe_bindings_generated.cppm"
_ANCHOR_RECIPE_PUSH_REL = "kdx/base/probe_push_context.cppm"
_ANCHOR_RECIPE_TYPES_REL = "kdx/base/probe_upscale_types.cppm"

_ANCHOR_RECIPE_CONSTANTS = """\
export inline constexpr std::string_view kProbeFwdState = "probe_fwd";
export inline constexpr std::string_view kProbeAdjState = "probe_adj";
export inline constexpr std::string_view kProbeAdjState2 = "probe_adj2";
export inline constexpr std::string_view kProbePrereqState = "probe_prereq";
export inline constexpr std::string_view kProbeAnchorState = "probe_tonemap";
export inline constexpr std::string_view kProbeLossState = "probe_loss";
export inline constexpr std::string_view kProbeTrainingState = "probe_training_state";
export inline constexpr std::string_view kProbeInName = "probe_in";
export inline constexpr std::string_view kProbeOutName = "probe_out";
export inline constexpr std::string_view kProbePhase1Name = "probe_phase_1";
export inline constexpr std::string_view kProbePhase2Name = "probe_phase_2";
export inline constexpr std::string_view kProbeParamName = "probe_param_buffer";
export inline constexpr std::string_view kProbeExposureName = "probe_exposure";
export inline constexpr std::string_view kProbeReactiveMaskName = "probe_reactive_mask";
export inline constexpr std::string_view kUpscaleDefaultExposureName = "probe_exposure";
export inline constexpr std::string_view kUpscaleDefaultReactivityMaskName =
    "probe_reactive_mask";
export inline constexpr std::string_view kRecipeChainColorInputRole = "chain_color_input";
export inline constexpr std::string_view kRecipeSamplerRoleName = "sampler_linear_clamp";
export inline constexpr std::array<std::string_view, 3> kComputePassStates{{
    "probe_loss", "probe_fwd", "probe_adj",
}};
export inline constexpr std::array<std::string_view, 1> kTrainingComputePassStates{{
    kProbeTrainingState,
}};
"""

_ANCHOR_RECIPE_VIEW_CATALOG = """\
constexpr std::array<ImageViewDecl, 4> kProbeImageDecls{{
    {.viewName = kProbeInName, .spec = {.name = "probe_in"}},
    {.viewName = kProbeOutName, .spec = {.name = "probe_out"}},
    {.viewName = kProbePhase1Name, .spec = {.name = "probe_phase_1"}},
    {.viewName = kProbePhase2Name, .spec = {.name = "probe_phase_2"}},
}};
constexpr std::array<ImageViewDecl, 2> kProbeExposureDecls{{
    {.viewName = kProbeExposureName, .spec = {.name = "probe_exposure"}},
    {.viewName = kProbeReactiveMaskName, .spec = {.name = "probe_reactive_mask"}},
}};
constexpr std::array<BufferViewDecl, 1> kProbeBufferDecls{{
    {.viewName = kProbeParamName, .spec = {.name = "probe_param_buffer"}},
}};
"""

_ANCHOR_RECIPE_OP_BASE = {
    "name": "probeOp",
    "passState": "probe_fwd",
    "sourceModule": "kdx/shaders/probe.slang",
    "entry": "probeOp",
    "diff": "autoBwd",
    "adjointEntry": "",
    "sourceAnchor": "float probeOp(float x)",
    "returnType": "float",
    "differentiable": True,
    "noDiff": False,
    "params": [{"name": "x", "type": "float", "out": False, "inOut": False}],
    "boundaryOpIds": ["probe.store_ste"],
}
_THIN_OP = {**_ANCHOR_RECIPE_OP_BASE, "diff": "autoBwdThinWrapper",
            "adjointEntry": "probeWrapper"}


def _probe_recipe_ops_json(ops: list[dict]) -> str:
    return json.dumps({"note": "synthetic", "ops": ops}, ensure_ascii=False, indent=2)


_ANCHOR_RECIPE_MATH_OPS_JSON = _probe_recipe_ops_json([_ANCHOR_RECIPE_OP_BASE])
_ANCHOR_RECIPE_MATH_OPS_THIN_MATCH = _probe_recipe_ops_json([_THIN_OP])
_ANCHOR_RECIPE_MATH_OPS_THIN_MISMATCH = _probe_recipe_ops_json(
    [{**_THIN_OP, "adjointEntry": "otherWrapper"}])
_ANCHOR_RECIPE_MATH_OPS_ORPHAN = _probe_recipe_ops_json([
    _ANCHOR_RECIPE_OP_BASE,
    {**_THIN_OP, "name": "probeOrphan", "entry": "probeOrphan"},
])
_ANCHOR_RECIPE_MATH_OPS_NONDIFF_UNUSED = _probe_recipe_ops_json([
    _ANCHOR_RECIPE_OP_BASE,
    {**_ANCHOR_RECIPE_OP_BASE, "name": "probeNonDiff", "entry": "probeNonDiff",
     "diff": "nonDiff", "boundaryOpIds": []},
])

_ANCHOR_RECIPE_MANIFEST = """\
return {
    rows = {
        {
            id = "grad_probe_1",
            pass = "probe",
            location = "probe",
            nonDiff = "x",
            forwardPreserved = "保留",
            backwardProxy = "STE",
            reason = "probe",
            paramRequired = "否",
        },
    },
}
"""

_ANCHOR_RECIPE_PARAM_REGISTRY = """\
constexpr std::array<UpscaleParamSpec, 1> kTunables{{
    p1("probe_param", G::rcas, S::trainableParamBuffer, D::smooth, true,
        0.5, 0.0, 1.0, kParams, "float probeParam;", "", "probe"),
}};
constexpr std::array<UpscaleBackwardCompletenessSpec, 1> kBackward{{
    {"probe_param", {kProbeFwdState}, {kProbeAdjState}, {kProbeFwdState}, 0u,
        UpscaleStructuralZeroKind::none, ""},
}};
"""

_ANCHOR_RECIPE_PUSH_CONTEXT = """\
module;
// @recipe-data.begin pushContext
inline constexpr std::array<UpscaleCanonicalPushField, 2> kUpscaleCanonicalPushFields{{
    {.name = "renderSize", .offset = 0, .size = 8,
        .typeKind = ComputePushFieldKind::Ivec2},
    {.name = "deltaPreExposure", .offset = 8, .size = 4,
        .typeKind = ComputePushFieldKind::Float},
}};
// @recipe-data.end pushContext
"""

_ANCHOR_RECIPE_UPSCALE_TYPES = """\
export struct UpscaleConstants {
    int32_t renderSize[2]{0, 0};
    float deltaPreExposure = 1.0f;
};
"""


def _probe_exec_metadata(thread_group=(8, 8, 1), extra_fields=(), field_override=None):
    fields = [
        {"name": "width", "offset": 0, "size": 4, "typeKind": "uint32", "padding": False},
        {"name": "height", "offset": 4, "size": 4, "typeKind": "uint32", "padding": False},
        {"name": "renderSize", "offset": 8, "size": 8, "typeKind": "ivec2",
         "padding": False},
        {"name": "deltaPreExposure", "offset": 16, "size": 4, "typeKind": "float",
         "padding": False},
    ]
    if field_override:
        for f in fields:
            if f["name"] in field_override:
                f["typeKind"] = field_override[f["name"]]
    fields.extend(extra_fields)
    return json.dumps({
        "note": "synthetic",
        "shaders": [{
            "shader": "probe_adj.slang",
            "entry": "main",
            "stage": "compute",
            "hasThreadGroup": True,
            "threadGroup": list(thread_group),
            "pushStruct": "ProbePush",
            "pushSize": 20,
            "pushFields": fields,
        }],
    }, ensure_ascii=False, indent=2)


_ANCHOR_RECIPE_BINDINGS = """\
export module probe_bindings;
namespace Knodax {
    inline constexpr std::array<RgComputeBinding, 6> kComputeBindings_probe_adj_slang{{
        {"g_a", 0, false, true},
        {"g_b", 1, false, true},
        {"g_c", 2, false, true},
        {"g_d", 3, false, true},
        {"g_e", 4, true, true},
        {"g_f", 5, false, false},
    }};
    inline constexpr std::array<RgComputeShaderBindings, 1> kComputeBindingTables{{
        {"probe_adj.slang", std::span<const RgComputeBinding>(
            kComputeBindings_probe_adj_slang)},
    }};
}
"""

_PROBE_PORTS = """\
const std::array<MathRecipePort, 7> kProbePorts{{
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbeExposureName},
        .role = RecipePortRole::externalSlot,
        .externalSlot = RecipeExternalSlot::exposure,
        .shaderBinding = "g_a"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbePhase1Name},
        .phase = RecipeEdgePhase::phaseA,
        .phaseRole = RecipePhaseRole::current,
        .phaseGroup = RecipePhaseGroup::internalUpscaled,
        .shaderBinding = "g_b"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbePhase2Name},
        .phase = RecipeEdgePhase::phaseB,
        .phaseRole = RecipePhaseRole::current,
        .phaseGroup = RecipePhaseGroup::internalUpscaled,
        .shaderBinding = "g_b"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image,
            .viewName = kRecipeChainColorInputRole},
        .source = RecipeBindingSource::chainColorInput,
        .shaderBinding = "g_c"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::buffer, .viewName = kProbeParamName},
        .usage = RecipeEdgeUsage::storageRead,
        .role = RecipePortRole::paramBuffer,
        .shaderBinding = "g_d"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbeOutName},
        .usage = RecipeEdgeUsage::storageImageWrite,
        .direction = RecipeEdgeDirection::output,
        .shaderBinding = "g_e"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image,
            .viewName = kRecipeSamplerRoleName},
        .role = RecipePortRole::sampler,
        .samplerRole = RecipeSamplerRole::linearClamp,
        .shaderBinding = "g_f"},
}};
"""

_PROBE_HISTORY_PORTS = _PROBE_PORTS.replace(
    '        .phase = RecipeEdgePhase::phaseA,\n'
    '        .phaseRole = RecipePhaseRole::current,\n'
    '        .phaseGroup = RecipePhaseGroup::internalUpscaled,\n'
    '        .shaderBinding = "g_b"},\n',
    '        .phase = RecipeEdgePhase::phaseA,\n'
    '        .edgePolicy = RecipeEdgePolicy::historyDetach,\n'
    '        .phaseRole = RecipePhaseRole::current,\n'
    '        .phaseGroup = RecipePhaseGroup::internalUpscaled,\n'
    '        .shaderBinding = "g_b",\n'
    '        .boundaryOpIds = kProbeHistoryBounds},\n').replace(
    '        .phase = RecipeEdgePhase::phaseB,\n'
    '        .phaseRole = RecipePhaseRole::current,\n'
    '        .phaseGroup = RecipePhaseGroup::internalUpscaled,\n'
    '        .shaderBinding = "g_b"},\n',
    '        .phase = RecipeEdgePhase::phaseB,\n'
    '        .edgePolicy = RecipeEdgePolicy::historyDetach,\n'
    '        .phaseRole = RecipePhaseRole::current,\n'
    '        .phaseGroup = RecipePhaseGroup::internalUpscaled,\n'
    '        .shaderBinding = "g_b"},\n')

_PROBE_HISTORY_ARRAY = (
    'const std::array<std::string_view, 1> kProbeHistoryBounds{{ "probe.history" }};\n')

_PROBE_HISTORY_BOUNDARY_OPS = """\
const std::array<BoundaryOpSpec, 3> kBoundaryOps{{
    {.id = "probe.store_ste", .kind = BoundaryOpKind::imageStoreQuant,
        .forwardBehavior = "store", .backwardProxy = "STE",
        .sourceFile = "kdx/shaders/probe.slang", .sourceAnchor = "probeStore"},
    {.id = "probe.finite", .kind = BoundaryOpKind::singularityGuard,
        .forwardBehavior = "finite", .backwardProxy = "0",
        .sourceFile = "kdx/shaders/probe.slang", .sourceAnchor = "probeFinite"},
    {.id = "probe.history", .kind = BoundaryOpKind::historyDetach,
        .forwardBehavior = "history read", .backwardProxy = "K=1 detach",
        .sourceFile = "kdx/shaders/probe.slang", .sourceAnchor = "probeHistory"},
}};
"""

_PROBE_LOSS_REDUCTION = """\
const std::array<MathReductionOpSpec, 1> kLossReductionOps{{
    {.passState = kProbeLossState,
        .sourceFile = "kdx/shaders/probe.slang",
        .sourceAnchor = "probeOp",
        .role = MathReductionOpRole::loss,
        .note = "probe fixed order reduction"},
}};
"""

_PROBE_LOSS_REDUCTION_DUP = """\
const std::array<MathReductionOpSpec, 2> kLossReductionOps{{
    {.passState = kProbeLossState,
        .sourceFile = "kdx/shaders/probe.slang",
        .sourceAnchor = "probeOp",
        .role = MathReductionOpRole::loss,
        .note = "probe fixed order reduction"},
    {.passState = kProbeLossState,
        .sourceFile = "kdx/shaders/probe.slang",
        .sourceAnchor = "probeOp",
        .role = MathReductionOpRole::lossReduce,
        .note = "duplicate pass state"},
}};
"""

_PROBE_RECIPE_DECL = """\
    {.id = RecipeId{1},
     .recipe = MathRecipe{
        .id = "probe",
        .forwardPassState = kProbeFwdState,
        .mode = MathRecipeMode::autogradFunction,
        .primaryOutputBinding = "g_e",
        .ports = kProbePorts,
        .ops = kProbeOps,
        .adjoint = MathRecipeAdjoint{
            .kind = RecipeAdjointKind::autoBwdThinWrapper,
            .adjointPassState = kProbeAdjState,
            .wrapperEntry = "probeWrapper",
            .sourceModule = "kdx/shaders/probe_adj.slang",
            .note = "static wrapper",
        },
    }},
"""

_PROBE_RECIPE_DECL_B = _PROBE_RECIPE_DECL.replace(
    '        .id = "probe",', '        .id = "probe2",').replace(
    ".adjointPassState = kProbeAdjState,", ".adjointPassState = kProbeAdjState2,")


def _probe_ops(op_name="probeOp", boundaries=("probe.store_ste", "probe.finite"),
               grads=("grad_probe_1",), params=("probe_param",), duplicate=False):
    def arr(name, items):
        if not items:
            return f"const std::array<std::string_view, 0> {name}{{}};\n"
        body = ", ".join(f'"{x}"' for x in items)
        return f"const std::array<std::string_view, {len(items)}> {name}{{{{ {body} }}}};\n"
    entry = ('{.name = "' + op_name + '", .boundaryOpIds = kProbeOpBoundary,'
             ' .gradManifestIds = kProbeOpGrads, .paramRefs = kProbeOpParams}')
    count = 2 if duplicate else 1
    ops_body = entry + ("," + entry if duplicate else "")
    return (arr("kProbeOpBoundary", list(boundaries))
            + arr("kProbeOpGrads", list(grads))
            + arr("kProbeOpParams", list(params))
            + f"const std::array<MathRecipeOp, {count}> kProbeOps{{{{{ops_body}}}}};\n")


def _probe_recipe_catalog(ports: str | None = None, ops: str | None = None,
                          decls: str | None = None, boundary_ops: str | None = None,
                          extra_arrays: str = "", decls_array: str | None = None,
                          loss_reduction: str | None = None) -> str:
    ports = ports if ports is not None else _PROBE_PORTS
    ops = ops if ops is not None else """\
const std::array<std::string_view, 2> kProbeOpBoundary{{
    "probe.store_ste", "probe.finite" }};
const std::array<std::string_view, 1> kProbeOpGrads{{ "grad_probe_1" }};
const std::array<std::string_view, 1> kProbeOpParams{{ "probe_param" }};
const std::array<MathRecipeOp, 1> kProbeOps{{
    {.name = "probeOp",
        .boundaryOpIds = kProbeOpBoundary,
        .gradManifestIds = kProbeOpGrads,
        .paramRefs = kProbeOpParams},
}};
"""
    decls = decls if decls is not None else _PROBE_RECIPE_DECL
    if decls_array is None:
        decls_array = ("const std::array<MathRecipeDecl, 1> kRecipeDecls{{\n"
                       + decls + "}};\n")
    boundary_ops = boundary_ops if boundary_ops is not None else """\
const std::array<BoundaryOpSpec, 2> kBoundaryOps{{
    {.id = "probe.store_ste", .kind = BoundaryOpKind::imageStoreQuant,
        .forwardBehavior = "store", .backwardProxy = "STE",
        .sourceFile = "kdx/shaders/probe.slang", .sourceAnchor = "probeStore"},
    {.id = "probe.finite", .kind = BoundaryOpKind::singularityGuard,
        .forwardBehavior = "finite", .backwardProxy = "0",
        .sourceFile = "kdx/shaders/probe.slang", .sourceAnchor = "probeFinite"},
}};
"""
    loss_reduction = (loss_reduction if loss_reduction is not None
                      else _PROBE_LOSS_REDUCTION)
    return (
        "// @recipe-data.begin boundaryOps\n" + boundary_ops
        + "// @recipe-data.end boundaryOps\n"
        + "// @recipe-data.begin recipes\n" + ports + ops + extra_arrays + decls_array
        + "// @recipe-data.end recipes\n"
        + "// @recipe-data.begin lossReductionOps\n" + loss_reduction
        + "// @recipe-data.end lossReductionOps\n"
    )


_ANCHOR_RECIPE_SOURCES = {
    "kdx/shaders/probe.slang": "float probeOp(float x)\nprobeStore\nprobeFinite\nprobeHistory\n",
    "kdx/shaders/probe_adj.slang": (
        "float probeWrapper(float x) { return x; }\n"
        "[numthreads(8, 8, 1)]\n"
        "void main() {}\n"),
}


def _recipe_anchor_run(**overrides):
    values = {
        "catalog": _probe_recipe_catalog(),
        "ops": _ANCHOR_RECIPE_MATH_OPS_JSON,
        "manifest": _ANCHOR_RECIPE_MANIFEST,
        "views": _ANCHOR_RECIPE_VIEW_CATALOG,
        "constants": _ANCHOR_RECIPE_CONSTANTS,
        "params": _ANCHOR_RECIPE_PARAM_REGISTRY,
        "sources": _ANCHOR_RECIPE_SOURCES,
        "metadata": _probe_exec_metadata(),
        "bindings": _ANCHOR_RECIPE_BINDINGS,
        "push_ctx": _ANCHOR_RECIPE_PUSH_CONTEXT,
        "up_types": _ANCHOR_RECIPE_UPSCALE_TYPES,
    }
    values.update(overrides)
    catalogs = values.get("catalogs")
    if catalogs is None:
        catalogs = [values["catalog"]]
    if len(catalogs) == 1:
        rels = [_ANCHOR_RECIPE_CATALOG_REL]
    else:
        rels = [f"{_ANCHOR_RECIPE_CATALOG_REL}.{i}" for i in range(len(catalogs))]
    return _reconcile_recipes(
        catalogs, values["ops"], values["manifest"], values["views"],
        values["constants"], values["params"], values["sources"].get,
        catalog_rels=rels,
        math_ops_rel=_ANCHOR_RECIPE_OPS_REL,
        manifest_rel=_ANCHOR_RECIPE_MANIFEST_REL,
        view_catalog_rel=_ANCHOR_RECIPE_VIEW_REL,
        constants_rel=_ANCHOR_RECIPE_CONST_REL,
        param_registry_rel=_ANCHOR_RECIPE_PARAM_REL,
        exec_metadata_text=values["metadata"],
        bindings_text=values["bindings"],
        push_context_text=values["push_ctx"],
        upscale_types_text=values["up_types"],
        exec_metadata_rel=_ANCHOR_RECIPE_META_REL,
        bindings_rel=_ANCHOR_RECIPE_BINDINGS_REL,
        push_context_rel=_ANCHOR_RECIPE_PUSH_REL)


_PROBE_CYCLE_PORTS_A = """\
const std::array<MathRecipePort, 2> kProbeCyclePortsA{{
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbeInName},
        .shaderBinding = "g_a"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbeOutName},
        .usage = RecipeEdgeUsage::storageImageWrite,
        .direction = RecipeEdgeDirection::output,
        .shaderBinding = "g_e"},
}};
"""
_PROBE_CYCLE_PORTS_B = """\
const std::array<MathRecipePort, 2> kProbeCyclePortsB{{
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbeOutName},
        .shaderBinding = "g_a"},
    {.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kProbeInName},
        .usage = RecipeEdgeUsage::storageImageWrite,
        .direction = RecipeEdgeDirection::output,
        .shaderBinding = "g_e"},
}};
"""
_PROBE_CYCLE_DECLS_ARRAY = (
    "const std::array<MathRecipeDecl, 2> kRecipeDecls{{\n"
    + _PROBE_RECIPE_DECL.replace(".ports = kProbePorts", ".ports = kProbeCyclePortsA")
    + _PROBE_RECIPE_DECL.replace(".ports = kProbePorts", ".ports = kProbeCyclePortsB")
      .replace('.id = "probe",', '.id = "probe2",')
      .replace(".adjointPassState = kProbeAdjState,", ".adjointPassState = kProbeAdjState2,")
    + "}};\n")
_PROBE_DUP_ID_DECLS_ARRAY = (
    "const std::array<MathRecipeDecl, 2> kRecipeDecls{{\n"
    + _PROBE_RECIPE_DECL
    + _PROBE_RECIPE_DECL.replace(".adjointPassState = kProbeAdjState,",
                                 ".adjointPassState = kProbeAdjState2,")
    + "}};\n")

# 每条 = (名字, kwargs_覆盖 dict, 期望 [(消息子串, severity)])
# 🔴 第一条必须是阳性对照：它不过 = 锚点把正常输入也判错。
_RECIPE_ANCHORS: tuple[tuple[str, dict, tuple[tuple[str, str], ...]], ...] = (
    ("阳性对照：合法新式 recipe 目录 + 元数据 + bindings + 规范上下文 → 0 条",
     {}, ()),
    ("math_ops.json 里未进 recipe 的 nonDiff op（无 adjointEntry）→ 不误报孤儿（阳性变体，0 条）",
     {"ops": _ANCHOR_RECIPE_MATH_OPS_NONDIFF_UNUSED}, ()),
    ("引用的 mathOp 不存在 → 报 op 不在 math_ops.json（warning）",
     {"catalog": _probe_recipe_catalog(
         ops=_probe_ops(op_name="probeMissing"))},
     (("mathOp 'probeMissing'", "warning"),)),
    ("引用的视图不在 catalog → 报不在 math_view_catalog（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace("kProbeOutName},", '"probe_missing"},', 1))},
     (("视图 'probe_missing'", "warning"),)),
    ("引用的边界 id 不在注册表 → 报 BoundaryOpSpec（warning）",
     {"catalog": _probe_recipe_catalog(
         ops=_probe_ops(boundaries=("probe.store_ste", "probe.missing")))},
     (("'probe.missing'", "warning"),)),
    ("引用的固定梯度行不存在 → 报 manifest 行（warning）",
     {"catalog": _probe_recipe_catalog(
         ops=_probe_ops(grads=("grad_missing",)))},
     (("'grad_missing'", "warning"),)),
    ("引用的参数不存在 → 报参数注册表（warning）",
     {"catalog": _probe_recipe_catalog(
         ops=_probe_ops(params=("probe_missing",)))},
     (("'probe_missing'", "warning"),)),
    ("重复引用同一 mathOp → 报重复引用（warning）",
     {"catalog": _probe_recipe_catalog(
         ops=_probe_ops(duplicate=True))},
     (("重复引用 mathOp", "warning"),)),
    ("相位别名只画单相（phaseA 无 phaseB）→ 报相位族必须成对（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace(
             "        .phase = RecipeEdgePhase::phaseB,\n", ""))},
     (("必须单端口或紧邻 phaseA/phaseB 相位对", "warning"),)),
    ("manualEntry 却无 entry / 仍带 wrapperEntry → 报缺导数入口（warning）",
     {"catalog": _probe_recipe_catalog(
         decls=_PROBE_RECIPE_DECL.replace(
             ".kind = RecipeAdjointKind::autoBwdThinWrapper",
             ".kind = RecipeAdjointKind::manualEntry"))},
     (("manualEntry 缺导数入口", "warning"),)),
    ("BoundaryOpSpec 锚漂（anchor 出现 0 次）→ 报锚漂（warning）",
     {"sources": {"kdx/shaders/probe.slang":
                  "float probeOp(float x)\nprobeFinite\nprobeHistory\n",
                  "kdx/shaders/probe_adj.slang": _ANCHOR_RECIPE_SOURCES["kdx/shaders/probe_adj.slang"]}},
     (("BoundaryOpSpec 'probe.store_ste' 的 sourceAnchor 出现 0 次", "warning"),)),
    ("BoundaryOpSpec 源文件读不到 → 报失效（error）",
     {"sources": {"kdx/shaders/probe_adj.slang": _ANCHOR_RECIPE_SOURCES["kdx/shaders/probe_adj.slang"]}},
     (("BoundaryOpSpec 'probe.store_ste' 的 sourceFile 读不到", "error"),)),
    ("mathOp 源码锚漂 → 报 sourceAnchor 出现 0 次（warning）",
     {"sources": {"kdx/shaders/probe.slang": "probeStore\nprobeFinite\nprobeHistory\n",
                  "kdx/shaders/probe_adj.slang": _ANCHOR_RECIPE_SOURCES["kdx/shaders/probe_adj.slang"]}},
     (("sourceAnchor 出现 0 次", "warning"),)),
    ("伴随入口符号在 sourceModule 里找不到 → 报入口漂移（warning）",
     {"sources": {"kdx/shaders/probe.slang":
                  "float probeOp(float x)\nprobeStore\nprobeFinite\nprobeHistory\n",
                  "kdx/shaders/probe_adj.slang": "[numthreads(8, 8, 1)]\nvoid main() {}\n"}},
     (("伴随入口 'probeWrapper'", "warning"),)),
    ("参数反向完备性表 adjoint 符号不符 → 报 adjointPasses（warning）",
     {"params": _ANCHOR_RECIPE_PARAM_REGISTRY.replace(
         "{kProbeFwdState}, {kProbeAdjState}", "{kProbeFwdState}, {kProbeFwdState}")},
     (("adjointPasses 不含 recipe adjointPassState", "warning"),)),
    ("缺少 boundaryOps 标记区段 → 报失效（error）",
     {"catalog": _probe_recipe_catalog().replace(
         "// @recipe-data.begin boundaryOps", "// removed")},
     (("boundaryOps 区段", "error"),)),
    ("缺少 recipes 标记区段 → 报失效（error）",
     {"catalog": _probe_recipe_catalog().replace(
         "// @recipe-data.begin recipes", "// removed")},
     (("recipes 区段", "error"),)),
    ("catalog 读不到 → 报失效（error）",
     {"catalog": None},
     (("读不到 recipe 目录", "error"),)),
    ("BoundaryOpSpec 注册表导出 0 条 → 报失效（error）",
     {"catalog": _probe_recipe_catalog(
         boundary_ops="const std::array<BoundaryOpSpec, 0> kBoundaryOps{{}};\n")},
     (("BoundaryOpSpec 注册表解析出 0 条", "error"),)),
    ("kRecipeDecls 为空 → 报扫描面为空（error）",
     {"catalog": _probe_recipe_catalog(decls_array=(
         "const std::array<MathRecipeDecl, 0> kRecipeDecls{{}};\n"))},
     (("kRecipeDecls 表或表为空", "error"),)),
    ("math_ops.json 读不到 → 报失效（error）",
     {"ops": None},
     (("读不到 math_ops.json", "error"),)),
    ("math_ops.json 解析失败 → 报失效（error）",
     {"ops": "{ not json"},
     (("math_ops.json JSON 解析失败", "error"),)),
    ("upscale_grad_manifest 解析失败 → 报失效（error）",
     {"manifest": "rows = { }"},
     (("upscale_grad_manifest Lua 解析失败", "error"),)),
    ("视图目录解析出 0 个 viewName → 报失效（error）",
     {"views": "// empty\n"},
     (("视图目录解析出 0 个 viewName", "error"),)),
    ("参数注册表解析出 0 个参数名 → 报失效（error）",
     {"params": "// empty\n"},
     (("参数注册表解析出 0 个参数名", "error"),)),
    ("契约常量解析出 0 条 → 报失效（error）",
     {"constants": "// empty\n"},
     (("契约常量解析出 0 条", "error"),)),
    ("相位别名串族（phaseB 视图不是同族 *_2）→ 报族不配对（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace(
             ".viewName = kProbePhase2Name}", ".viewName = kProbePhase1Name}"))},
     (("相位别名族不配对", "warning"),)),
    ("缺 binding（shader 有但 recipe 漏）→ 报未被端口覆盖（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace('.shaderBinding = "g_c"', '.shaderBinding = "g_missing"'))},
     (("shader binding 'g_c' 未被端口覆盖", "warning"),
      ("多余 binding", "warning"))),
    ("多余 binding（recipe 有但 shader 没有）→ 报不在 shader 反射表（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace('.shaderBinding = "g_a"', '.shaderBinding = "g_extra"'))},
     (("不在 shader 反射 binding 表", "warning"),)),
    ("重复覆盖（同一 shaderBinding 两端口）→ 报重复覆盖（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace('.shaderBinding = "g_c"', '.shaderBinding = "g_d"'))},
     (("重复覆盖", "warning"),)),
    ("未知 push 字段 → 报在规范上下文找不到（warning）",
     {"metadata": _probe_exec_metadata(extra_fields=[
         {"name": "bogusField", "offset": 20, "size": 4, "typeKind": "float",
          "padding": False}])},
     (("push 字段 'bogusField' 在规范帧常量上下文里找不到", "warning"),)),
    ("push 字段类型不符 → 报类型不符（warning）",
     {"metadata": _probe_exec_metadata(field_override={"renderSize": "float"})},
     (("push 字段 'renderSize' 类型不符", "warning"),)),
    ("缺主输出标注 → 报缺主输出（warning）",
     {"catalog": _probe_recipe_catalog(
         decls=_PROBE_RECIPE_DECL.replace(
             '.primaryOutputBinding = "g_e",',
             '.primaryOutputBinding = "g_none",'))},
     (("缺主输出", "warning"),)),
    ("workgroup 漂移（反射元数据 ≠ 源码 numthreads）→ 报 workgroup 漂移（warning）",
     {"metadata": _probe_exec_metadata(thread_group=(16, 8, 1))},
     (("workgroup 漂移", "warning"),)),
    ("端口依赖成环（A↔B 互相消费输出）→ 报端口依赖成环（error）",
     {"catalog": _probe_recipe_catalog(
         extra_arrays=_PROBE_CYCLE_PORTS_A + _PROBE_CYCLE_PORTS_B,
         decls_array=_PROBE_CYCLE_DECLS_ARRAY)},
     (("端口依赖成环", "error"),)),
    ("两条 recipe 同 id → 报 recipe id 重复（error）",
     {"catalog": _probe_recipe_catalog(decls_array=_PROBE_DUP_ID_DECLS_ARRAY)},
     (("recipe id 重复", "error"),)),
    ("chainColorInput 绑定用错角色占位名 → 报必须用角色占位名（warning）",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace(".viewName = kRecipeChainColorInputRole}",
                                    ".viewName = kProbeInName}"))},
     (("chainColorInput", "warning"),)),
    ("多份目录文件间常量表重名 → 报失效（error，数组名必须全局唯一）",
     {"catalogs": [_probe_recipe_catalog(), _probe_recipe_catalog()]},
     (("在 recipe 目录文件间重名", "error"),)),
    ("反射执行元数据读不到 → 报失效（error）",
     {"metadata": None},
     (("读不到反射执行元数据", "error"),)),
    ("compute_bindings_generated 读不到 → 报失效（error）",
     {"bindings": None},
     (("读不到 compute_bindings_generated", "error"),)),
    ("push 规范上下文读不到 → 报失效（error）",
     {"push_ctx": None},
     (("读不到 push 规范上下文", "error"),)),
    ("push 规范上下文与 UpscaleConstants 字段集不一致 → 报失效（error）",
     {"up_types": "export struct UpscaleConstants { float renderSize = 0.0f; };\n"},
     (("push 规范上下文与 UpscaleConstants", "error"),)),
    ("mathOp adjointEntry == recipe wrapperEntry（薄包装匹配）→ 0 条",
     {"ops": _ANCHOR_RECIPE_MATH_OPS_THIN_MATCH}, ()),
    ("mathOp adjointEntry ≠ recipe wrapperEntry → 报不匹配（warning）",
     {"ops": _ANCHOR_RECIPE_MATH_OPS_THIN_MISMATCH},
     (("≠ adjoint.wrapperEntry", "warning"),)),
    ("mathOp 带 adjointEntry 但无 recipe 引用 → 报孤儿（warning）",
     {"ops": _ANCHOR_RECIPE_MATH_OPS_ORPHAN},
     (("未被任何 recipe 引用（孤儿）", "warning"),)),
    ("lossReductionOps passState 不在 pass state 词表 → 报 error",
     {"catalog": _probe_recipe_catalog(loss_reduction=_PROBE_LOSS_REDUCTION.replace(
         ".passState = kProbeLossState", '.passState = "probe_unknown_pass"'))},
     (("不在 pass state 词表", "error"),)),
    ("训练扩展 kTraining*PassStates 数组标识符解析 → 合法（阳性变体，0 条）",
     {"catalog": _probe_recipe_catalog(loss_reduction=_PROBE_LOSS_REDUCTION.replace(
         ".passState = kProbeLossState", ".passState = kProbeTrainingState"))},
     ()),
    ("lossReductionOps 锚漂（anchor 出现 0 次）→ 报 warning",
     {"catalog": _probe_recipe_catalog(loss_reduction=_PROBE_LOSS_REDUCTION.replace(
         '.sourceAnchor = "probeOp"', '.sourceAnchor = "probeMissingAnchor"'))},
     (("lossReductionOps 'probe_loss'", "warning"), ("出现 0 次", "warning"))),
    ("lossReductionOps sourceFile 读不到 → 报 error",
     {"catalog": _probe_recipe_catalog(loss_reduction=_PROBE_LOSS_REDUCTION.replace(
         "kdx/shaders/probe.slang", "kdx/shaders/probe_missing.slang"))},
     (("lossReductionOps 'probe_loss' 的 sourceFile 读不到", "error"),)),
    ("lossReductionOps passState 重复 → 报 error",
     {"catalog": _probe_recipe_catalog(loss_reduction=_PROBE_LOSS_REDUCTION_DUP)},
     (("passState 重复", "error"),)),
    ("lossReductionOps 空表 → 报扫描面为空（error）",
     {"catalog": _probe_recipe_catalog(loss_reduction="")},
     (("lossReductionOps 解析出 0 条", "error"),)),
    ("缺少 lossReductionOps 标记区段 → 报失效（error）",
     {"catalog": _probe_recipe_catalog().replace(
         "// @recipe-data.begin lossReductionOps", "// removed")},
     (("lossReductionOps 区段", "error"),)),
    ("historyDetach 相位对 + historyDetach 边界 + 两端一致 → 0 条",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_HISTORY_PORTS,
         boundary_ops=_PROBE_HISTORY_BOUNDARY_OPS,
         extra_arrays=_PROBE_HISTORY_ARRAY)}, ()),
    ("historyDetach 相位对两端 edgePolicy 不一致 → 报 warning",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_HISTORY_PORTS.replace(
             "        .phase = RecipeEdgePhase::phaseB,\n"
             "        .edgePolicy = RecipeEdgePolicy::historyDetach,\n",
             "        .phase = RecipeEdgePhase::phaseB,\n"),
         boundary_ops=_PROBE_HISTORY_BOUNDARY_OPS,
         extra_arrays=_PROBE_HISTORY_ARRAY)},
     (("edgePolicy 必须两端一致", "warning"),)),
    ("historyDetach 相位对缺 kind=historyDetach 边界 → 报 warning",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_HISTORY_PORTS.replace(
             ",\n        .boundaryOpIds = kProbeHistoryBounds", ""),
         boundary_ops=_PROBE_HISTORY_BOUNDARY_OPS,
         extra_arrays=_PROBE_HISTORY_ARRAY)},
     (("必须引用一条 kind=historyDetach 的边界", "warning"),)),
    ("historyDetach 边界未被策略端口引用 → 报 orphan warning",
     {"catalog": _probe_recipe_catalog(boundary_ops=_PROBE_HISTORY_BOUNDARY_OPS)},
     (("未被任何 historyDetach 策略端口引用", "warning"),)),
    ("historyDetach 用在输出边 → 报语义 warning",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace(
             "        .usage = RecipeEdgeUsage::storageImageWrite,\n"
             "        .direction = RecipeEdgeDirection::output,\n"
             '        .shaderBinding = "g_e"},',
             "        .usage = RecipeEdgeUsage::storageImageWrite,\n"
             "        .direction = RecipeEdgeDirection::output,\n"
             "        .edgePolicy = RecipeEdgePolicy::historyDetach,\n"
             '        .shaderBinding = "g_e"},'))},
     (("historyDetach 只允许 graphView + input + sampleRead + image 的 catalogView 相位对",
       "warning"),)),
    ("historyDetach 用在 chainColorInput → 报语义 warning",
     {"catalog": _probe_recipe_catalog(
         ports=_PROBE_PORTS.replace(
             "        .source = RecipeBindingSource::chainColorInput,\n"
             '        .shaderBinding = "g_c"},',
             "        .source = RecipeBindingSource::chainColorInput,\n"
             "        .edgePolicy = RecipeEdgePolicy::historyDetach,\n"
             '        .shaderBinding = "g_c"},'))},
     (("historyDetach 只允许", "warning"),)),
)


def _recipe_anchor_fail(name: str, why: str) -> Warning:
    return Warning("tools/checks/rules_math_view.py", 0,
                   f"MathRecipe 规则自检失效：「{name}」{why}", "error")


def _recipe_anchor_self_check() -> list[Warning]:
    out: list[Warning] = []
    for name, overrides, want in _RECIPE_ANCHORS:
        found, _counts = _recipe_anchor_run(**overrides)
        if not want:
            if found:
                detail = "；".join(f"[{w.severity}] {w.msg}" for w in found[:3])
                out.append(_recipe_anchor_fail(
                    name, f"是阳性对照，期望 0 条，实得 {len(found)} 条：{detail}"))
            continue
        for sub, sev in want:
            if not any(sub in w.msg and w.severity == sev for w in found):
                detail = ("；".join(f"[{w.severity}] {w.msg}" for w in found) or "0 条")
                out.append(_recipe_anchor_fail(
                    name, f"期望报出 {sev} 级且含 {sub!r} 的条目，实得：{detail}"))
    return out


# ─── 主规则与读数 ────────────────────────────────────────────────────────────

def math_recipe_checks() -> list[Warning]:
    """MathRecipe 目录对账（recipe ↔ math_ops ↔ manifest ↔ 视图/参数/反射元数据/binding/push）。"""
    ws = _recipe_anchor_self_check()
    RECIPE_SCAN.clear()
    cache: dict[str, str | None] = {}

    def load_source(rel: str) -> str | None:
        if rel not in cache:
            cache[rel] = read_text(Path(ROOT) / rel)
        return cache[rel]

    constants_text = "\n".join(
        read_text(Path(ROOT) / rel) or "" for rel in MATH_RECIPE_CONSTANT_FILES)
    view_text = "\n".join(
        read_text(Path(ROOT) / rel) or "" for rel in MATH_RECIPE_VIEW_CATALOGS)
    found, counts = _reconcile_recipes(
        [read_text(Path(ROOT) / rel) for rel in MATH_RECIPE_CATALOGS],
        read_text(Path(ROOT) / MATH_OPS_JSON),
        read_text(Path(ROOT) / UPSCALE_GRAD_MANIFEST),
        view_text, constants_text,
        "\n".join(read_text(Path(ROOT) / rel) or ""
                  for rel in (UPSCALE_PARAM_REGISTRY_IMPL, UPSCALE_PARAM_REGISTRY_BACKWARD)),
        load_source,
        catalog_rels=MATH_RECIPE_CATALOGS,
        exec_metadata_text=read_text(Path(ROOT) / MATH_RECIPE_EXEC_METADATA_JSON),
        bindings_text=read_text(Path(ROOT) / MATH_RECIPE_COMPUTE_BINDINGS_CPPM),
        push_context_text=read_text(Path(ROOT) / UPSCALE_PUSH_CONTEXT_CPPM),
        upscale_types_text=read_text(Path(ROOT) / UPSCALE_TYPES_CPPM),
        exec_metadata_rel=MATH_RECIPE_EXEC_METADATA_JSON,
        bindings_rel=MATH_RECIPE_COMPUTE_BINDINGS_CPPM,
        push_context_rel=UPSCALE_PUSH_CONTEXT_CPPM,
        additional_exec_metadata=[(
            read_text(Path(ROOT) / MATH_RECIPE_TRAINING_EXEC_METADATA_JSON),
            MATH_RECIPE_TRAINING_EXEC_METADATA_JSON)],
        additional_bindings=[(
            read_text(Path(ROOT) / MATH_RECIPE_TRAINING_COMPUTE_BINDINGS_CPPM),
            MATH_RECIPE_TRAINING_COMPUTE_BINDINGS_CPPM)])
    RECIPE_SCAN.update(counts)
    ws.extend(found)
    return ws


def math_recipe_readout() -> str:
    """最近一次执行的覆盖面读数；空串 = 规则没跑到（main.py 据此报「本次未执行」）。"""
    if not RECIPE_SCAN:
        return ""
    if RECIPE_SCAN.get("recipes", 0) == 0:
        return "**扫描面为空**（见上面的 ERROR）"
    return (f"{RECIPE_SCAN.get('recipes', 0)} 条 recipe / op 引用 {RECIPE_SCAN.get('ops', 0)}"
            f" / 视图 {RECIPE_SCAN.get('视图', 0)}（动态 {RECIPE_SCAN.get('动态视图', 0)}）"
            f" / 边界 {RECIPE_SCAN.get('边界', 0)}"
            f"（锚 {RECIPE_SCAN.get('边界锚', 0)}） / 梯度行 {RECIPE_SCAN.get('梯度行', 0)}"
            f" / 参数 {RECIPE_SCAN.get('参数', 0)}"
            f" / push 字段 {RECIPE_SCAN.get('push字段', 0)}"
            f" / 入口 {RECIPE_SCAN.get('入口', 0)}"
            f" / workgroup {RECIPE_SCAN.get('workgroup', 0)}"
            f" / loss/reduction {RECIPE_SCAN.get('loss/reduction', 0)}")
