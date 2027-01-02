"""层内 zone 方向与同层无环（SCC）检查（docs/引擎分层细化_plan.md §4 阶段 0/1）。

## 两份判据（与 cross-layer lib_layering 同源，不另建层归属解析）

1. **同层无环**：对 `rules_layers.build_module_graph(layer_of_file)` 的模块基名图
   （`module X:part;` 已并入主模块 X），逐层取同层诱导子图跑 Tarjan；size>1 的
   SCC 是环。存量 4 个环登记在 `tools/checks/zone_baseline.json` 的 `known_sccs`，
   基线内放行；基线外新环 error（成员 + 环内边 文件:行号）；基线有而当前已消失
   = 基线陈旧 error（按只准降收账）。

2. **层内 zone 方向**：`kdx/CMakeLists.txt` 的七份 `KDX_<LAYER>_ZONES` 有序表
   是唯一 tier 真相源（低 tier→高 tier）。import 目标 zone 的 tier 必须
   <= 源 zone 的 tier。**边按文件/分区单元粒度建**：`rules_layers.build_module_graph`
   按主模块基名合并后 `main` 是跨 7 个 app zone 的单一节点（阶段 0 实测），无法
   表达 §3.1 的 app zone 归属；这里用 `parse_module_file` 解析每个文件的相对导入
   `:part` → `<base>:part`，`import main:part;` 解析到具体分区；目标不存在但 base
   已知时落到该 base 主文件；外部模块忽略。只在同层内判 tier。

## 阶段 0/1 存量棘轮与「未迁移」状态

当前 664 个 `.cppm` 仍按阶段 0 扁平目录放置（层根下直接躺文件），除
`kdx/generated/` 受控叶区外没有文件的 zone 可由路径解析。此时活规则**不能**把
0 命中读成「层内方向全合规」：`layer_zones_readout()` 显式打印已迁移文件数
（阶段 0 = 0/664）、存量 SCC/越级基线数，并标「未迁移阶段不激活」。阶段 1 把
某层文件搬进 `<zone>/` 后，该层自动启用跨 zone 违例对账：
- 基线内违例签名放行（`known_zone_violations`，签名忽略目录/行号，避免搬目录失配）；
- 基线外新违例 error（文件:行号 + 源/目标 zone + 模块名）；
- 已迁移层的基线条目若当前不再出现 = 基线陈旧 error（阶段 2 清零过程中的收账提醒）。
未迁移层不报基线陈旧（否则阶段 0 全扁平会被误报）。

## 阳性/阴性锚点

`zone_scope_checks()` 用合成 fixture 直接喂纯分析函数（不依赖真实仓库内容）：
反向 import / 同层环 / zone 表缺失/空/重复/兜底名 / 未知 zone 目录 / 新越级边 /
基线陈旧必须红；合规/同 zone/扁平未迁移/基线内存量/SCC 基线内必须绿。每条锚点
消费规则本体，规则静默失效时阳性锚点会失败——不允许「规则没跑到 = 0 警告」。
"""

import json
import re
from collections import defaultdict
from pathlib import Path
from typing import NamedTuple

from config import (LIB_LAYER_EXTRA_LIST_VARS, LIB_LAYER_LIST_VARS, LIB_LAYER_ORDER,
                    LIB_LAYER_ZONE_VARS, ROOT, ZONE_BASELINE_FILE,
                    ZONE_FORBIDDEN_NAMES)
from fs import read_text
from models import Warning
from rules_layers import build_module_graph, parse_layer_of_file
from rules_text import parse_module_file

# 读数字典（空 = 规则没跑/没跑完整；main.py 据此打「本次未执行」）
SCAN_LAYER_ZONES: dict[str, str] = {}

_ZONE_SET_RX_CACHE: dict[str, re.Pattern[str]] = {}
_DIR_PAIRS_RX = re.compile(r"set\(\s*KDX_DIR_LIST_PAIRS\b(.*?)\)", re.S)
_DIR_PAIR_ENTRY_RX = re.compile(r'"([A-Za-z0-9_]+)=([\w./-]+)"')


# ─── 纯解析：zone 表与层根（CMakeLists 是唯一真相源）────────────────────────────

def parse_zone_tables(cmake_text: str) -> tuple[dict[int, list[str]], list[str]]:
    """从 kdx/CMakeLists.txt 抓七份 `set(KDX_*_ZONES ...)` 有序表。

    @return ({层序号: [zone, ...]}, 失效原因列表)。缺失任一层/空表/重复/
            含禁用兜底名均进失效列表——失效必须出声，不能静默返回空表。
    """
    tables: dict[int, list[str]] = {}
    errors: list[str] = []
    if not cmake_text:
        return {}, ["zone 表解析：kdx/CMakeLists.txt 读不到或为空，本规则未执行"]
    for layer, var in enumerate(LIB_LAYER_ZONE_VARS):
        rx = _ZONE_SET_RX_CACHE.get(var)
        if rx is None:
            rx = re.compile(rf"set\(\s*{re.escape(var)}\b(.*?)\n\s*\)", re.S)
            _ZONE_SET_RX_CACHE[var] = rx
        m = rx.search(cmake_text)
        if not m:
            errors.append(f"zone 表解析：kdx/CMakeLists.txt 缺少 set({var} ...) 声明")
            continue
        entries: list[str] = []
        for line in m.group(1).splitlines():
            code = line.split("#", 1)[0].strip()
            if not code:
                continue
            for tok in code.split():
                tok = tok.strip().strip('"')
                if tok:
                    entries.append(tok)
        if not entries:
            errors.append(f"zone 表解析：{var} 为空（必须显式给出有序 zone 列表）")
        seen: set[str] = set()
        dups: list[str] = []
        for z in entries:
            if z in seen:
                dups.append(z)
            seen.add(z)
        if dups:
            errors.append(f"zone 表解析：{var} 有重复 zone 名 {sorted(set(dups))}")
        bad = sorted(z for z in entries if z in ZONE_FORBIDDEN_NAMES)
        if bad:
            errors.append(
                f"zone 表解析：{var} 含禁用兜底 zone 名 {bad}"
                "（docs/引擎分层细化_plan.md §3.1 禁止 misc/other/common）")
        tables[layer] = entries
    return tables, errors


def parse_layer_roots(cmake_text: str) -> tuple[dict[int, str], list[str]]:
    """从 `KDX_DIR_LIST_PAIRS` 解析「层序号 → 层根目录」（不另建目录真相源）。"""
    roots: dict[int, str] = {}
    errors: list[str] = []
    if not cmake_text:
        return {}, ["层根解析：kdx/CMakeLists.txt 读不到或为空，本规则未执行"]
    m = _DIR_PAIRS_RX.search(cmake_text)
    if not m:
        return {}, ["层根解析：kdx/CMakeLists.txt 缺少 set(KDX_DIR_LIST_PAIRS ...)"]
    var_to_layer = {v: i for i, v in enumerate(LIB_LAYER_LIST_VARS)}
    var_to_layer.update({v: layer for v, layer in LIB_LAYER_EXTRA_LIST_VARS})
    for var, root in _DIR_PAIR_ENTRY_RX.findall(m.group(1)):
        if var in var_to_layer:
            roots[var_to_layer[var]] = root
    missing = [LIB_LAYER_LIST_VARS[i]
               for i in range(len(LIB_LAYER_LIST_VARS)) if i not in roots]
    if missing:
        errors.append(
            f"层根解析：KDX_DIR_LIST_PAIRS 缺少 {'、'.join(missing)} 的层根映射"
            "（层根唯一真相源 = kdx/CMakeLists.txt）")
    return roots, errors


def resolve_file_zone(rel: str, layer: int, zones_by_layer: dict[int, list[str]],
                      roots_by_layer: dict[int, str]) -> tuple[str | None, bool, str | None]:
    """文件 → (zone | None, 是否已物理迁移进 zone 目录, 失效原因 | None)。

    - `kdx/generated/` → 受控叶区 `generated`（不要求迁目录，migrated=False）；
    - 其余：相对层根无 `/`（直接躺层根）= 阶段 0 扁平未迁移 → (None, False, None)；
    - 相对层根第一段命中本层 zone 表 → (zone, True, None)；
    - 未知子目录 / 不在层根下 / 层声明不出 generated → (None, False, 原因)。
    """
    zones = zones_by_layer.get(layer)
    root = roots_by_layer.get(layer)
    if zones is None:
        return None, False, f"层 {LIB_LAYER_ORDER[layer]} 没有 zone 表"
    if not root:
        return None, False, f"层 {LIB_LAYER_ORDER[layer]} 没有层根映射"
    if rel.startswith("kdx/generated/"):
        if "generated" not in zones:
            return None, False, (f"kdx/generated/ 文件属于受控叶区 'generated'，"
                                 f"但层 {LIB_LAYER_ORDER[layer]} 的 zone 表未声明 generated")
        return "generated", False, None
    prefix = f"kdx/{root}/"
    if not rel.startswith(prefix):
        return None, False, f"文件不在层根 kdx/{root}/ 下（登记层与目录不符）"
    rest = rel[len(prefix):]
    if "/" not in rest:
        return None, False, None  # 阶段 0/1 扁平未迁移
    first = rest.split("/", 1)[0]
    if first not in zones:
        return None, False, (f"未知 zone 目录 '{first}'（不在层 "
                             f"{LIB_LAYER_ORDER[layer]} 的 zone 表 {zones} 中）")
    return first, True, None


# ─── 纯规则本体：zone 方向（文件/分区粒度）──────────────────────────────────────

class ZoneViolation(NamedTuple):
    layer: int
    layer_name: str
    src_file: str
    line: int
    src_zone: str
    dst_zone: str
    dst_module: str
    signature: str


def _zone_direction_scan(
        files: dict[str, str], layer_of_file: dict[str, int],
        zones_by_layer: dict[int, list[str]], roots_by_layer: dict[int, str],
        layer_names: tuple[str, ...], known_violations: set[str],
        zone_override: dict[str, str] | None = None,
) -> tuple[list[Warning], list[ZoneViolation], dict[str, object]]:
    """规则本体（不碰磁盘）：文件级 zone 越级边 + 存量棘轮/陈旧检查。

    `zone_override` 仅用于阶段 0 基线生成（候选 zone 映射），live 规则不传——
    live 只认「文件实际住进 <zone>/ 目录」这一份事实。
    """
    warnings: list[Warning] = []
    zone_of: dict[str, str | None] = {}
    migrated: set[str] = set()

    if zone_override is not None:
        for rel in sorted(layer_of_file):
            z = zone_override.get(rel)
            zone_of[rel] = z
    else:
        for rel, layer in sorted(layer_of_file.items()):
            z, mig, err = resolve_file_zone(rel, layer, zones_by_layer, roots_by_layer)
            zone_of[rel] = z
            if mig:
                migrated.add(rel)
            if err:
                warnings.append(Warning(rel, 0,
                    f"层内 zone 目录非法：{err}（失败必须出声；阶段 1 目录 ↔ zone 表必须一致）",
                    "error"))

    parsed = {}
    name_to_file: dict[str, str] = {}
    dup_names: list[str] = []
    for rel in sorted(layer_of_file):
        src = files.get(rel)
        if src is None:
            continue
        scan = parse_module_file(src)
        if scan.name is None:
            warnings.append(Warning(rel, 0,
                "层内 zone 规则：已登记模块解析不出 module 声明，本次方向检查不完整",
                "error"))
            continue
        if scan.name in name_to_file:
            dup_names.append(f"{scan.name}（{name_to_file[scan.name]} / {rel}）")
        name_to_file.setdefault(scan.name, rel)
        parsed[rel] = scan
    if dup_names:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"层内 zone 规则：模块名重复声明 {dup_names[:3]}——方向检查不完整", "error"))

    base_files: dict[str, list[str]] = defaultdict(list)
    for rel, scan in parsed.items():
        base_files[scan.name.split(":")[0]].append(rel)
    primary: dict[str, str] = {}
    for base, fs in base_files.items():
        cand = [r for r in fs if parsed[r].name == base]
        primary[base] = sorted(cand)[0] if cand else sorted(fs)[0]

    tier_by_layer = {layer: {z: i for i, z in enumerate(zs)}
                     for layer, zs in zones_by_layer.items()}
    violations: list[ZoneViolation] = []
    for rel in sorted(parsed):
        scan = parsed[rel]
        layer = layer_of_file[rel]
        lname = layer_names[layer]
        src_zone = zone_of.get(rel)
        base = scan.name.split(":")[0]
        for imp, line in scan.imps.items():
            target = (base + imp) if imp.startswith(":") else imp
            if target == scan.name:
                continue
            tf = name_to_file.get(target)
            if tf is None:
                tb = target.split(":")[0]
                if tb in primary:
                    tf = primary[tb]
                else:
                    continue  # 外部模块（kdxstd / kdxvk / doctest …）
            if tf == rel:
                continue
            if layer_of_file.get(tf) != layer:
                continue  # 跨层由 rules_layers.lib_layering_checks 管
            dst_zone = zone_of.get(tf)
            if src_zone is None or dst_zone is None:
                continue  # 未迁移（阶段 0 全扁平 / 阶段 1 部分迁移）：不产生 zone 边
            if src_zone == dst_zone:
                continue
            tiers = tier_by_layer.get(layer, {})
            if src_zone not in tiers or dst_zone not in tiers:
                warnings.append(Warning(rel, line,
                    f"层内 zone 表缺失：{lname} 的边 {src_zone} → {dst_zone} 不在本层 zone 表 "
                    f"{list(tiers)} 中——zone 表与文件路径解析不一致", "error"))
                continue
            if tiers[dst_zone] > tiers[src_zone]:
                sig = f"{lname}|{Path(rel).name}|{src_zone}->{dst_zone}|{target}"
                violations.append(ZoneViolation(
                    layer, lname, rel, line, src_zone, dst_zone, target, sig))

    observed_sigs = {v.signature for v in violations}
    new_count = 0
    known_count = 0
    for v in violations:
        if v.signature in known_violations:
            known_count += 1
            continue
        new_count += 1
        tiers = tier_by_layer[v.layer]
        warnings.append(Warning(v.src_file, v.line,
            f"层内 zone 越级：{v.layer_name} 的 {v.src_file}:{v.line} import {v.dst_module}，"
            f"源 zone {v.src_zone}(tier {tiers[v.src_zone]}) → 目标 zone "
            f"{v.dst_zone}(tier {tiers[v.dst_zone]})；import 只能同 zone 或向更低 tier"
            f"（目标 tier 必须 <= 源 tier）。要么调整归属 zone，要么改依赖方向"
            f"（阶段 2 清零，不做长期豁免；签名 {v.signature}）", "error"))

    layer_files: dict[int, list[str]] = defaultdict(list)
    for rel, layer in layer_of_file.items():
        layer_files[layer].append(rel)
    # 「整层已迁移进 zone 目录」才启用基线段陈旧对账：否则半迁移时尚未落成 zone 边的
    # 基线条目会被误报陈旧（新越级边仍照报）。
    fully_zoned_layers = {
        layer_names[layer] for layer, rels in layer_files.items()
        if rels and all(zone_of.get(rel) is not None for rel in rels)
    }
    migrated_layers = {layer_names[layer_of_file[rel]]
                       for rel in migrated if rel in layer_of_file}
    stale_count = 0
    for sig in sorted(known_violations):
        lname = sig.split("|", 1)[0]
        if lname in fully_zoned_layers and sig not in observed_sigs:
            stale_count += 1
            warnings.append(Warning(ZONE_BASELINE_FILE, 0,
                f"层内 zone 越级基线陈旧：{sig} 当前已不存在（该层已迁移进 zone 目录）——"
                f"按只准降收账，删除该条目并重写 {ZONE_BASELINE_FILE}", "error"))

    stats: dict[str, object] = {
        "total_files": len(layer_of_file),
        "migrated_files": len(migrated),
        "migrated_layers": sorted(migrated_layers),
        "active": bool(migrated_layers),
        "observed": len(violations),
        "known": known_count,
        "new": new_count,
        "stale": stale_count,
        "baseline": len(known_violations),
    }
    return warnings, violations, stats


# ─── 纯规则本体：同层 SCC（模块基名图）─────────────────────────────────────────

def _tarjan(adj: dict[str, list[str]]) -> list[list[str]]:
    index: dict[str, int] = {}
    low: dict[str, int] = {}
    onstack: set[str] = set()
    stack: list[str] = []
    out: list[list[str]] = []
    counter = [0]

    def strong(v: str) -> None:
        index[v] = low[v] = counter[0]
        counter[0] += 1
        stack.append(v)
        onstack.add(v)
        for w in adj.get(v, ()):
            if w not in index:
                strong(w)
                low[v] = min(low[v], low[w])
            elif w in onstack:
                low[v] = min(low[v], index[w])
        if low[v] == index[v]:
            comp: list[str] = []
            while True:
                w = stack.pop()
                onstack.remove(w)
                comp.append(w)
                if w == v:
                    break
            out.append(sorted(comp))

    for v in sorted(adj):
        if v not in index:
            strong(v)
    return out


def _same_layer_sccs(adj: dict[str, dict[str, tuple[str, int]]],
                     where: dict[str, tuple[int, str]],
                     ) -> list[tuple[int, tuple[str, ...]]]:
    """逐层同层诱导子图上的 size>1 SCC（按层序号、成员排序稳定输出）。"""
    comps: list[tuple[int, tuple[str, ...]]] = []
    for layer in range(len(LIB_LAYER_ORDER)):
        nodes = sorted(m for m, (l, _f) in where.items() if l == layer)
        if not nodes:
            continue
        sub = {m: sorted(t for t in adj.get(m, {})
                         if t in where and where[t][0] == layer)
               for m in nodes}
        for c in _tarjan(sub):
            if len(c) > 1:
                comps.append((layer, tuple(c)))
    comps.sort(key=lambda x: (x[0], x[1]))
    return comps


def _scc_checks_from_graph(
        adj: dict[str, dict[str, tuple[str, int]]],
        where: dict[str, tuple[int, str]],
        known_sccs: dict[str, set[frozenset[str]]],
        layer_names: tuple[str, ...] = LIB_LAYER_ORDER,
) -> tuple[list[Warning], dict[str, int]]:
    """纯函数：模块基名图 → SCC 判定（基线内放行；基线外 error；基线陈旧 error）。"""
    warnings: list[Warning] = []
    comps = _same_layer_sccs(adj, where)
    observed_by_layer: dict[str, set[frozenset[str]]] = defaultdict(set)
    new_count = 0
    for layer, members in comps:
        lname = layer_names[layer]
        comp_set = frozenset(members)
        observed_by_layer[lname].add(comp_set)
        if comp_set in known_sccs.get(lname, set()):
            continue
        new_count += 1
        mem = set(members)
        ring_edges: list[str] = []
        anchor_rel = where[members[0]][1]
        anchor_line = 0
        for m in members:
            for t, (rel, line) in sorted(adj.get(m, {}).items()):
                if t in mem and where.get(t, (None,))[0] == layer:
                    ring_edges.append(f"{m}→{t} ({rel}:{line})")
                    if anchor_line == 0:
                        anchor_rel, anchor_line = rel, line
        warnings.append(Warning(anchor_rel, anchor_line,
            f"层内 SCC 环（同层无环红线）：{lname} 出现基线外强连通环 "
            f"{{{', '.join(members)}}}；环内边："
            f"{'；'.join(ring_edges) if ring_edges else '（未解析到同层边）'}。"
            f"处置 = docs/引擎分层细化_plan.md 阶段 2 拆环（共享值下沉 / 经 ctx 注入 / 合并），"
            f"不要登记进 {ZONE_BASELINE_FILE} 当长期豁免", "error"))

    stale_count = 0
    for lname, comps_base in sorted(known_sccs.items()):
        obs = observed_by_layer.get(lname, set())
        for comp in sorted(comps_base, key=lambda s: (len(s), sorted(s))):
            if comp not in obs:
                stale_count += 1
                warnings.append(Warning(ZONE_BASELINE_FILE, 0,
                    f"层内 SCC 基线陈旧：{lname} 登记的 SCC {{{', '.join(sorted(comp))}}} "
                    f"当前已不存在——按只准降收账，删除该条目并更新 {ZONE_BASELINE_FILE}",
                    "error"))

    stats = {
        "current": len(comps),
        "baseline": sum(len(v) for v in known_sccs.values()),
        "new": new_count,
        "stale": stale_count,
    }
    return warnings, stats


# ─── 基线读取 ────────────────────────────────────────────────────────────────

def load_zone_baseline() -> tuple[dict[str, object] | None, str | None]:
    """读 zone 存量棘轮基线 → ({"known_sccs": dict[str,set[frozenset]],
    "known_zone_violations": set[str]}, 不可用原因)。"""
    path = Path(ROOT) / ZONE_BASELINE_FILE
    if not path.is_file():
        return None, f"zone 基线文件不存在：{ZONE_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return None, f"zone 基线文件读不出来：{ZONE_BASELINE_FILE}（{type(e).__name__}: {e}）"
    if not isinstance(data, dict):
        return None, f"zone 基线顶层不是 JSON 对象：{ZONE_BASELINE_FILE}"
    raw_sccs = data.get("known_sccs")
    raw_viol = data.get("known_zone_violations")
    if not isinstance(raw_sccs, dict):
        return None, f"zone 基线缺 `known_sccs` 对象：{ZONE_BASELINE_FILE}"
    if not isinstance(raw_viol, list):
        return None, f"zone 基线缺 `known_zone_violations` 列表：{ZONE_BASELINE_FILE}"
    known_sccs: dict[str, set[frozenset[str]]] = {}
    for lname, comps in raw_sccs.items():
        if lname not in LIB_LAYER_ORDER:
            return None, f"zone 基线 `known_sccs` 有未知层名 '{lname}'：{ZONE_BASELINE_FILE}"
        if not isinstance(comps, list):
            return None, f"zone 基线 `known_sccs.{lname}` 不是列表：{ZONE_BASELINE_FILE}"
        parsed: set[frozenset[str]] = set()
        for comp in comps:
            if (not isinstance(comp, list) or len(comp) < 2
                    or any(not isinstance(m, str) or not m for m in comp)):
                return None, (f"zone 基线 `known_sccs.{lname}` 条目不是成员≥2 的字符串列表："
                              f"{ZONE_BASELINE_FILE}")
            parsed.add(frozenset(comp))
        known_sccs[lname] = parsed
    known_viol: set[str] = set()
    for sig in raw_viol:
        if not isinstance(sig, str) or sig.count("|") != 3:
            return None, (f"zone 基线 `known_zone_violations` 签名格式不符"
                          f"（应为 layer|文件名|src->dst|目标模块）: {sig!r}")
        known_viol.add(sig)
    return {"known_sccs": known_sccs, "known_zone_violations": known_viol}, None


# ─── live 包装（读盘；与 fixturs 分开）─────────────────────────────────────────

def _load_live_cmake() -> tuple[dict[int, list[str]] | None,
                                dict[int, str] | None, list[Warning]]:
    cmake = read_text(f"{ROOT}/kdx/CMakeLists.txt")
    if cmake is None:
        return None, None, [Warning("kdx/CMakeLists.txt", 0,
            "层内 zone 规则：读不到 kdx/CMakeLists.txt，规则本次**未执行**", "error")]
    zones, zerrs = parse_zone_tables(cmake)
    roots, rerrs = parse_layer_roots(cmake)
    errs = [Warning("kdx/CMakeLists.txt", 0,
                    f"层内 zone 表/层根配置失效：{msg}（规则本次**未完整执行**）", "error")
            for msg in (zerrs + rerrs)]
    if errs:
        return None, None, errs
    return zones, roots, []


def layer_zone_checks() -> list[Warning]:
    """live：zone 表/层根解析 + 文件→zone 解析 + 同层跨 zone 方向（含基线棘轮）。"""
    zones, roots, cfg_warnings = _load_live_cmake()
    if cfg_warnings:
        SCAN_LAYER_ZONES.clear()
        return cfg_warnings
    baseline, berr = load_zone_baseline()
    if berr or baseline is None:
        SCAN_LAYER_ZONES.clear()
        return [Warning(ZONE_BASELINE_FILE, 0,
            f"层内 zone 方向检查**未执行**：{berr or '基线不可用'}——这不是「方向合规」；"
            f"修复 {ZONE_BASELINE_FILE} 后重跑", "error")]
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        SCAN_LAYER_ZONES.clear()
        return [Warning("kdx/CMakeLists.txt", 0,
            "层内 zone 方向检查：七份模块清单解析为空，规则本次**未执行**", "error")]
    files: dict[str, str] = {}
    warnings: list[Warning] = []
    for rel in sorted(layer_of_file):
        src = read_text(f"{ROOT}/{rel}")
        if src is None:
            warnings.append(Warning(rel, 0,
                "层内 zone 规则：已登记模块文件读不到，方向检查不完整", "error"))
        else:
            files[rel] = src
    if not files:
        SCAN_LAYER_ZONES.clear()
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "层内 zone 方向检查：一个模块文件都没读到，规则本次**未执行**", "error"))
        return warnings
    known_viol = baseline["known_zone_violations"]
    assert isinstance(known_viol, set)
    ws, _violations, stats = _zone_direction_scan(
        files, layer_of_file, zones or {}, roots or {}, LIB_LAYER_ORDER, known_viol)
    warnings.extend(ws)
    SCAN_LAYER_ZONES.update({
        "layers": str(len(zones or {})),
        "zone_count": str(sum(len(v) for v in (zones or {}).values())),
        "migrated": f"{stats['migrated_files']}/{stats['total_files']}",
        "violations_total": str(stats["observed"]),
        "violations_new": str(stats["new"]),
        "violations_known": str(stats["known"]),
        "violations_baseline": str(stats["baseline"]),
        "active": "1" if stats["active"] else "0",
    })
    return warnings


def layer_scc_checks() -> list[Warning]:
    """live：同层 SCC（build_module_graph 基名口径）+ 基线棘轮。"""
    baseline, berr = load_zone_baseline()
    if berr or baseline is None:
        return [Warning(ZONE_BASELINE_FILE, 0,
            f"同层 SCC 检查**未执行**：{berr or '基线不可用'}——这不是「无环」；"
            f"修复 {ZONE_BASELINE_FILE} 后重跑", "error")]
    layer_of_file = parse_layer_of_file()
    if not layer_of_file:
        return [Warning("kdx/CMakeLists.txt", 0,
            "同层 SCC 检查：七份模块清单解析为空，规则本次**未执行**", "error")]
    adj, where, broken = build_module_graph(layer_of_file)
    warnings: list[Warning] = []
    if broken:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            f"同层 SCC 检查：{len(broken)} 个已登记模块解析失败（前 3 条："
            f"{'；'.join(broken[:3])}）——SCC 图**不完整**", "error"))
    if not where:
        warnings.append(Warning("kdx/CMakeLists.txt", 0,
            "同层 SCC 检查：模块基名图一个节点都没有（扫描面为空），规则本次**未执行**",
            "error"))
        return warnings
    known_sccs = baseline["known_sccs"]
    assert isinstance(known_sccs, dict)
    ws, stats = _scc_checks_from_graph(adj, where, known_sccs, LIB_LAYER_ORDER)
    warnings.extend(ws)
    SCAN_LAYER_ZONES.update({
        "scc_current": str(stats["current"]),
        "scc_baseline": str(stats["baseline"]),
        "scc_new": str(stats["new"]),
    })
    return warnings


def layer_zones_readout() -> str:
    """读数字典 → 一行文本；空串 = 规则没跑（main.py 打「本次未执行」）。"""
    if not SCAN_LAYER_ZONES:
        return ""
    if "zone_count" not in SCAN_LAYER_ZONES or "scc_current" not in SCAN_LAYER_ZONES:
        return ""
    base_v = SCAN_LAYER_ZONES.get("violations_baseline", "0")
    new_v = SCAN_LAYER_ZONES.get("violations_new", "0")
    if SCAN_LAYER_ZONES.get("active") == "1":
        viol = (f"跨 zone 越级 {new_v} 条（基线 {base_v} 条，存量 "
                f"{SCAN_LAYER_ZONES.get('violations_known', '0')}，已激活）")
    else:
        viol = f"跨 zone 越级 {new_v} 条（基线 {base_v} 条，未迁移阶段不激活）"
    return (f"zone 表 {SCAN_LAYER_ZONES['layers']} 层/"
            f"{SCAN_LAYER_ZONES['zone_count']} zone / 已迁移 "
            f"{SCAN_LAYER_ZONES['migrated']} 文件 / 同层 SCC "
            f"{SCAN_LAYER_ZONES['scc_current']} 个（基线 "
            f"{SCAN_LAYER_ZONES['scc_baseline']}，新增 {SCAN_LAYER_ZONES['scc_new']}）/ "
            f"{viol}")


# ─── 阳性/阴性锚点（合成 fixture 直接喂纯函数）─────────────────────────────────

def _fixture_cmake_zone_text(
        overrides: dict[str, list[str]] | None = None,
        drop: str | None = None) -> str:
    """合成 kdx/CMakeLists.txt 的最小 zone 表片段（喂 parse_zone_tables）。"""
    lines: list[str] = []
    for var in LIB_LAYER_ZONE_VARS:
        if var == drop:
            continue
        vals = (overrides or {}).get(var, ["core", "model"])
        lines.append(f"set({var}")
        lines.extend(f"    {z}   # 合成注释" for z in vals)
        lines.append(")")
    return "\n".join(lines) + "\n"


def _fixture_roots_text(drop: str | None = None) -> str:
    lines = ["set(KDX_DIR_LIST_PAIRS"]
    for var, root in zip(LIB_LAYER_LIST_VARS,
                         ("base", "gfx", "scene", "frame",
                          "game/mesh_editor", "game/editor", "app")):
        if var == drop:
            continue
        lines.append(f'    "{var}={root}"')
    lines[-1] += ")"
    return "\n".join(lines) + "\n"


def _fixture_zones() -> tuple[dict[int, list[str]], dict[int, str]]:
    zones = {0: ["core", "model"]}
    roots = {0: "base"}
    return zones, roots


def _anchor_has(warnings: list[Warning], needle: str) -> bool:
    return any(w.severity == "error" and needle in w.msg for w in warnings)


def zone_scope_checks() -> list[Warning]:
    """阶段 0 量具自检：正反锚点直接喂规则本体；任一失效 → error 出声。"""
    out: list[Warning] = []

    def fail(name: str, detail: str) -> None:
        out.append(Warning("tools/checks/rules_zones.py", 0,
            f"层内 zone/SCC 锚点失效：「{name}」{detail}", "error"))

    # ── zone 表解析锚点 ──
    zones, errs = parse_zone_tables(_fixture_cmake_zone_text())
    if errs or len(zones) != len(LIB_LAYER_ZONE_VARS):
        fail("合法 zone 表必须解析成功", f"实得 errors={errs} / 层数={len(zones)}")
    _z, errs = parse_zone_tables(_fixture_cmake_zone_text(drop="KDX_BASE_ZONES"))
    if not any("缺少 set(KDX_BASE_ZONES" in e for e in errs):
        fail("缺层 zone 表必须报失效", f"实得 errors={errs}")
    _z, errs = parse_zone_tables(_fixture_cmake_zone_text(
        overrides={"KDX_BASE_ZONES": []}))
    if not any("为空" in e for e in errs):
        fail("空 zone 表必须报失效", f"实得 errors={errs}")
    _z, errs = parse_zone_tables(_fixture_cmake_zone_text(
        overrides={"KDX_BASE_ZONES": ["core", "core"]}))
    if not any("重复" in e for e in errs):
        fail("重复 zone 名必须报失效", f"实得 errors={errs}")
    for bad in ("misc", "other", "common"):
        _z, errs = parse_zone_tables(_fixture_cmake_zone_text(
            overrides={"KDX_BASE_ZONES": ["core", bad]}))
        if not any("禁用兜底" in e and bad in e for e in errs):
            fail(f"兜底 zone 名 {bad} 必须报失效", f"实得 errors={errs}")

    # ── 层根解析锚点（KDX_DIR_LIST_PAIRS 是唯一层根真相源）──
    roots, errs = parse_layer_roots(_fixture_roots_text())
    if errs or roots.get(4) != "game/mesh_editor" or roots.get(5) != "game/editor":
        fail("层根映射必须来自 KDX_DIR_LIST_PAIRS",
             f"实得 roots={roots} errors={errs}")
    _r, errs = parse_layer_roots(_fixture_roots_text(drop="KDX_APP_MODULE_SOURCES"))
    if not any("缺少 KDX_APP_MODULE_SOURCES" in e for e in errs):
        fail("层根映射缺失必须报失效", f"实得 errors={errs}")

    # ── 文件→zone 解析锚点 ──
    fz, mig, err = resolve_file_zone("kdx/base/core/a.cppm", 0, *_fixture_zones())
    if err or fz != "core" or not mig:
        fail("zone 目录内文件必须解析为已迁移", f"实得 zone={fz} migrated={mig} err={err}")
    fz, mig, err = resolve_file_zone("kdx/base/flat.cppm", 0, *_fixture_zones())
    if err or fz is not None or mig:
        fail("扁平层根文件必须解析为未迁移且不报错",
             f"实得 zone={fz} migrated={mig} err={err}")
    fz, mig, err = resolve_file_zone("kdx/generated/g.cppm", 0,
                                     {0: ["core", "model", "generated"]}, {0: "base"})
    if err or fz != "generated" or mig:
        fail("generated 受控叶区应解析为 generated 且不计已迁移",
             f"实得 zone={fz} migrated={mig} err={err}")
    _fz, _mig, err = resolve_file_zone("kdx/base/wat/x.cppm", 0, *_fixture_zones())
    if not err or "未知 zone 目录" not in err:
        fail("未知 zone 目录必须解析报错", f"实得 err={err}")

    # ── 同层跨 zone 方向锚点（纯函数 _zone_direction_scan）──
    def run_dir(files: dict[str, str], baseline: set[str] | None = None):
        lof = {rel: 0 for rel in files}
        return _zone_direction_scan(files, lof, *_fixture_zones(),
                                    LIB_LAYER_ORDER, baseline or set())

    # 合规：高 tier(model) import 低 tier(core) + 同 zone → 0
    ws, _v, stats = run_dir({
        "kdx/base/core/c.cppm": "export module c;\n",
        "kdx/base/model/m.cppm": "export module m;\nimport c;\n",
        "kdx/base/core/c2.cppm": "export module c2;\nimport c;\n",
    })
    if ws:
        fail("合规 zone 依赖必须绿", f"误报 {[w.msg for w in ws]}")
    # 反向 import：低 tier(core) → 高 tier(model) → 必须红
    rev_files = {
        "kdx/base/core/c.cppm": "export module c;\nimport m;\n",
        "kdx/base/model/m.cppm": "export module m;\n",
    }
    ws, _v, _s = run_dir(rev_files)
    if not _anchor_has(ws, "层内 zone 越级"):
        fail("反向 zone import 必须报 error", f"实得 {[w.msg for w in ws]}")
    sig = "kdxbase|c.cppm|core->model|m"
    ws_base, _v, _s = run_dir(rev_files, {sig})
    if ws_base:
        fail("基线内跨 zone 存量必须放行", f"误报 {[w.msg for w in ws_base]}")
    _ws_stale, _v, _s = run_dir(rev_files, {sig, "kdxbase|gone.cppm|core->model|m"})
    if not _anchor_has(_ws_stale, "基线陈旧"):
        fail("已迁移层基线项消失必须报陈旧 error",
             f"实得 {[w.msg for w in _ws_stale]}")
    # 扁平未迁移：不产生 zone 边也不报错；未迁移层基线项不判陈旧
    flat_files = {"kdx/base/flat.cppm": "export module flat;\nimport other;\n",
                  "kdx/base/other.cppm": "export module other;\n"}
    ws_flat, _v, stats_flat = run_dir(flat_files, {"kdxbase|gone.cppm|core->model|x"})
    if ws_flat or stats_flat["migrated_files"] != 0 or stats_flat["active"]:
        fail("扁平未迁移状态必须 0 命中且标明未激活",
             f"实得 ws={[w.msg for w in ws_flat]} stats={stats_flat}")
    # 半迁移（一层里部分文件已进 zone、部分仍扁平）：基线项暂时不可观测，不得误报陈旧；
    # 但新越级边仍必须红（锚点防「半迁移 = 全局静默」）。
    partial_files = {
        "kdx/base/core/c.cppm": "export module c;\nimport m;\n",
        "kdx/base/m.cppm": "export module m;\n",
    }
    ws_partial, _v, stats_partial = run_dir(
        partial_files, {"kdxbase|c.cppm|core->model|m"})
    if ws_partial or not stats_partial["active"]:
        fail("半迁移层必须激活但不得误报基线陈旧",
             f"实得 ws={[w.msg for w in ws_partial]} stats={stats_partial}")
    partial_new = {
        "kdx/base/core/c.cppm": "export module c;\nimport m;\n",
        "kdx/base/model/m.cppm": "export module m;\n",
    }
    zone_override_partial = {"kdx/base/core/c.cppm": "core",
                             "kdx/base/model/m.cppm": "model"}
    lof_partial = {rel: 0 for rel in partial_new}
    ws_partial_new, _v, _s = _zone_direction_scan(
        partial_new, lof_partial, *_fixture_zones(), LIB_LAYER_ORDER, set(),
        zone_override_partial)
    if not _anchor_has(ws_partial_new, "层内 zone 越级"):
        fail("半迁移/zone 映射下新越级边必须报 error",
             f"实得 {[w.msg for w in ws_partial_new]}")
    # 未知 zone 目录（即使无 import 边）必须 error
    ws_unk, _v, _s = run_dir({"kdx/base/wat/x.cppm": "export module x;\n"})
    if not _anchor_has(ws_unk, "层内 zone 目录非法"):
        fail("未知 zone 目录必须报 error", f"实得 {[w.msg for w in ws_unk]}")

    # ── 同层 SCC 锚点（纯函数 _scc_checks_from_graph）──
    def scc_fixture(edges: dict[str, list[str]],
                    known: dict[str, set[frozenset[str]]]):
        adj = {m: {t: (f"kdx/base/{m}.cppm", i + 2)
                   for i, t in enumerate(tgts)}
               for m, tgts in edges.items()}
        where = {m: (0, f"kdx/base/{m}.cppm") for m in edges}
        return _scc_checks_from_graph(adj, where, known, LIB_LAYER_ORDER)

    ws, st = scc_fixture({"a": ["b"], "b": ["a"]}, {})
    if not _anchor_has(ws, "层内 SCC 环") or st["new"] != 1:
        fail("同层合成环必须报 error", f"实得 ws={[w.msg for w in ws]} stats={st}")
    ws, st = scc_fixture({"a": ["b"], "b": []}, {})
    if ws or st["current"] != 0:
        fail("无环链必须绿", f"实得 ws={[w.msg for w in ws]} stats={st}")
    ws, st = scc_fixture({"a": ["b"], "b": ["a"]},
                         {"kdxbase": {frozenset({"a", "b"})}})
    if ws or st["new"] != 0 or st["current"] != 1 or st["baseline"] != 1:
        fail("SCC 基线条目内必须放行", f"实得 ws={[w.msg for w in ws]} stats={st}")
    ws, st = scc_fixture({"a": ["b"], "b": []},
                         {"kdxbase": {frozenset({"x", "y"})}})
    if not _anchor_has(ws, "SCC 基线陈旧"):
        fail("消失的 SCC 基线条目必须报陈旧 error",
             f"实得 ws={[w.msg for w in ws]} stats={st}")
    return out
