"""Lua 角色头 / 路径归属 / 受控 import / 数据档越权（docs/Lua角色与资产路径治理_规范.md）。

单一真相源 = `kdx/lua_roles.lua`（经 `tools/lua_roles.py` 载入）。与 `lua_cpp::lua.header`
同一套头部规则：只扫顶部连续 `--!` 行，允许 BOM/首行 shebang；未知指令/空/重复/非法词报错。

规则：
1. 全仓自有 `.lua`（排除 build/ 与 third_party/）必须带合法 `--!role`；
2. 角色必须是封闭合法基础元组（可选规范序 `experimental` 前缀），且路径命中该元组规范模式；
3. `import(...)` 只许单一字符串字面量，且只有运行时形态（script/plan/lib）可发起；
4. 纯数据档（config/sidecar/doc/descriptor/schema/table）禁止调用运行时宿主 FFI。

失效必须出声：扫描面为空、schema 读不到/解析出 0 条、正反锚点失效都报 error。
"""

from __future__ import annotations

import json
import posixpath
import re
import sys
from pathlib import Path

from config import (
    LUA_CLOSURE_BASELINE_COMMENT,
    LUA_CLOSURE_BASELINE_FILE,
    LUA_CLOSURE_UPDATE_CMD,
    LUA_DATA_FORMS,
    LUA_IMPORT_ALLOWED_FORMS,
    LUA_ROLE_DOC_ANCHOR,
    LUA_ROLES_GENERATED_FILE,
    LUA_ROLES_SCHEMA_FILE,
    LUA_RUNTIME_FFI_CALLS,
    ROOT,
)
from fs import read_text
from models import Warning
from rules_rpc import LuaParseError, parse_lua_table

sys.path.insert(0, str(Path(ROOT) / "tools"))
import lua_roles as lr  # type: ignore  # noqa: E402

_SCAN_NOTES: dict[str, int] = {}
_TOKEN_RE = re.compile(r"^[a-z0-9_-]+$")
_IMPORT_CALL_RE = re.compile(r"\bimport\s*\(")
_IMPORT_LITERAL_RE = re.compile(r"""^\s*(?:"([^"\n]*)"|'([^'\n]*)')\s*\)""")


# ─── 文件头（lua.header 的同规则 Python 镜像）────────────────────────────────────

def _split_header_tokens(text: str) -> list[str]:
    return [t for t in re.split(r"[ \t]+", text.strip()) if t]


def parse_lua_header(source: str) -> tuple[dict, list[tuple[int, str]]]:
    """扫顶部连续 `--!` 行 → ({strict, roles}, [(0-based line, message)...])。"""
    errors: list[tuple[int, str]] = []
    header = {"strict": "unspecified", "roles": []}
    src = source[1:] if source.startswith("\ufeff") else source
    lines = src.split("\n")
    line_no = 0
    if lines and lines[0].startswith("#!"):
        line_no = 1
    role_seen = False
    while line_no < len(lines):
        raw = lines[line_no]
        if raw.endswith("\r"):
            raw = raw[:-1]
        line = raw.strip()
        if not line.startswith("--!"):
            break
        tokens = _split_header_tokens(line[3:])
        if not tokens:
            errors.append((line_no, "empty header directive"))
            line_no += 1
            continue
        name = tokens[0]
        if name in ("strict", "compat"):
            if len(tokens) != 1:
                errors.append((line_no, f"directive '--!{name}' takes no arguments"))
            elif name == "strict":
                header["strict"] = "strict"
            elif header["strict"] != "strict":
                header["strict"] = "compat"
        elif name == "role":
            if len(tokens) < 2:
                errors.append((line_no, "'--!role' requires at least one token"))
            elif role_seen:
                errors.append((line_no, "duplicate '--!role' declaration"))
            else:
                role_seen = True
                for tok in tokens[1:]:
                    if not _TOKEN_RE.match(tok):
                        errors.append((line_no,
                            f"invalid role token '{tok}': only [a-z0-9_-] allowed"))
                    elif tok in header["roles"]:
                        errors.append((line_no, f"duplicate role token '{tok}'"))
                    else:
                        header["roles"].append(tok)
        else:
            errors.append((line_no, f"unknown header directive '--!{name}'"))
        line_no += 1
    return header, errors


# ─── 去注释 / 掩码字符串（保行号与字节位置）────────────────────────────────────

def _strip_lua_comments(src: str) -> str:
    """把 Lua 注释换空格（保换行），字符串字面量原样保留。"""
    out = list(src)
    n = len(src)
    i = 0
    while i < n:
        ch = src[i]
        if ch in "\"'":
            quote = ch
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                    continue
                if src[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        if src.startswith("--", i):
            # 长注释 --[=*[ ... ]=*]
            m = re.match(r"--\[(=*)\[", src[i:])
            if m:
                eq = m.group(1)
                close = "]" + eq + "]"
                end = src.find(close, i + len(m.group(0)))
                stop = n if end < 0 else end + len(close)
            else:
                nl = src.find("\n", i)
                stop = n if nl < 0 else nl
            for j in range(i, stop):
                if out[j] != "\n":
                    out[j] = " "
            i = stop
            continue
        if src.startswith("[[", i) or re.match(r"\[(=*)\[", src[i:]):
            m = re.match(r"\[(=*)\[", src[i:])
            if m:
                eq = m.group(1)
                close = "]" + eq + "]"
                end = src.find(close, i + len(m.group(0)))
                i = n if end < 0 else end + len(close)
                continue
        i += 1
    return "".join(out)


def _mask_lua_strings(src: str) -> str:
    """把字符串内容换空格（保留引号/长度/换行），用于找代码标识符。"""
    out = list(src)
    n = len(src)
    i = 0
    while i < n:
        ch = src[i]
        if ch in "\"'":
            quote = ch
            j = i + 1
            while j < n:
                if src[j] == "\\":
                    j += 2
                    continue
                if src[j] == quote:
                    break
                j += 1
            for k in range(i + 1, min(j, n)):
                if out[k] != "\n":
                    out[k] = " "
            i = j + 1
            continue
        if ch == "[":
            m = re.match(r"\[(=*)\[", src[i:])
            if m:
                eq = m.group(1)
                close = "]" + eq + "]"
                end = src.find(close, i + len(m.group(0)))
                stop = n if end < 0 else end
                for k in range(i, stop):
                    if out[k] != "\n":
                        out[k] = " "
                i = n if end < 0 else end + len(close)
                continue
        i += 1
    return "".join(out)


def _line_of(src: str, pos: int) -> int:
    return src.count("\n", 0, pos) + 1


def _scan_imports(src: str, form: str, rel: str) -> list[Warning]:
    out: list[Warning] = []
    no_comments = _strip_lua_comments(src)
    masked = _mask_lua_strings(no_comments)
    for m in _IMPORT_CALL_RE.finditer(masked):
        line = _line_of(src, m.start())
        rest = no_comments[m.end():]
        literal = _IMPORT_LITERAL_RE.match(rest)
        if literal is None:
            out.append(Warning(rel, line,
                "import 只允许单一字符串字面量：import(\"id\")——变量/拼接/表达式一律拒绝",
                "error"))
            continue
        if form not in LUA_IMPORT_ALLOWED_FORMS:
            out.append(Warning(rel, line,
                f"角色形态 '{form}' 是纯数据档，禁止调用 import()（允许发起："
                f"{'/'.join(LUA_IMPORT_ALLOWED_FORMS)}）", "error"))
        target = literal.group(1) if literal.group(1) is not None else literal.group(2)
        if not target:
            out.append(Warning(rel, line, "import 的目标 id 不能为空", "error"))
    return out


def _scan_runtime_calls(src: str, form: str, rel: str) -> list[Warning]:
    if form not in LUA_DATA_FORMS:
        return []
    out: list[Warning] = []
    no_comments = _strip_lua_comments(src)
    masked = _mask_lua_strings(no_comments)
    for name in LUA_RUNTIME_FFI_CALLS:
        for m in re.finditer(rf"\b{re.escape(name)}\s*\(", masked):
            out.append(Warning(rel, _line_of(src, m.start()),
                f"纯数据档（形态 '{form}'）禁止调用运行时宿主 FFI '{name}()'", "error"))
    return out


def _scan_role_file(rel: str, src: str, schema: dict) -> list[Warning]:
    out: list[Warning] = []
    header, errors = parse_lua_header(src)
    for line, msg in errors:
        out.append(Warning(rel, line + 1, f"Lua 文件头错误：{msg}", "error"))
    roles = header["roles"]
    if not roles:
        out.append(Warning(rel, 1, "缺少 `--!role` 头（每个 .lua 必须声明角色）", "error"))
        return out
    try:
        parsed = lr.parse_role_tokens(roles, schema)
    except lr.LuaRolesError as exc:
        out.append(Warning(rel, 1, f"非法角色头：{exc}", "error"))
        return out
    entry = lr.find_tuple(schema, parsed["form"], parsed["domain"])
    assert entry is not None
    if not lr.tuple_matches_path(entry, rel):
        patterns = " / ".join(entry["paths"])
        role_text = " ".join(roles)
        out.append(Warning(rel, 1,
            f"角色 '{role_text}' 与该路径不符（规范路径：{patterns}）", "error"))
    out.extend(_scan_imports(src, parsed["form"], rel))
    out.extend(_scan_runtime_calls(src, parsed["form"], rel))
    return out


def _scan_lua_files() -> list[str]:
    paths: list[str] = []
    root = Path(ROOT)
    for p in root.rglob("*.lua"):
        rel = p.relative_to(root).as_posix()
        if rel.startswith(("build/", "third_party/", ".git/")):
            continue
        paths.append(rel)
    return sorted(paths)


def lua_role_checks() -> list[Warning]:
    schema = lr.load_schema()
    files = _scan_lua_files()
    warnings: list[Warning] = []
    if not files:
        warnings.append(Warning(LUA_ROLES_SCHEMA_FILE, 0,
            "Lua 角色检查**未执行**：扫描面为空——这不是「没有问题」", "error"))
    if len(schema.get("tuples", [])) == 0:
        warnings.append(Warning(LUA_ROLES_SCHEMA_FILE, 0,
            f"{LUA_ROLES_SCHEMA_FILE} 解析出 0 条基础元组——规则未生效", "error"))
    exp_count = 0
    forms: dict[str, int] = {}
    for rel in files:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            warnings.append(Warning(rel, 0, "Lua 文件读不到（检查扫描面）", "error"))
            continue
        header, _ = parse_lua_header(src)
        roles = header["roles"]
        if roles and len(roles) == 3 and roles[0] == schema["experimental_token"]:
            exp_count += 1
        if roles:
            key = " ".join(roles[1:] if roles and roles[0] == schema["experimental_token"] else roles)
            forms[key] = forms.get(key, 0) + 1
        warnings.extend(_scan_role_file(rel, src, schema))
    _SCAN_NOTES.clear()
    _SCAN_NOTES.update({
        "files": len(files),
        "experimental": exp_count,
        "tuples": len(schema["tuples"]),
        "forms": len(forms),
    })
    return warnings


def lua_readout() -> str:
    if not _SCAN_NOTES:
        return ""
    return (f"{_SCAN_NOTES['files']} 个 .lua / {_SCAN_NOTES['tuples']} 条基础元组 / "
            f"{_SCAN_NOTES['experimental']} 个 experimental / {_SCAN_NOTES['forms']} 组角色")


# ─── M4：资产/脚本引用闭合 + 债-161 可机械化棘轮投影 ─────────────────────────────

_CLOSURE_NOTES: dict[str, int] = {}
_CLOSURE_ACTUAL: dict[str, object] = {}
_SCALE_UNIT_RE = re.compile(
    r"\bscale\s*=\s*(?:0?\.0*1(?:0*)?|1(?:\.0*)?[eE]-2)\b")


def _parse_data_source(src: str) -> list | dict:
    """读本仓数据档的顶层 `return { … }`（先去注释；BOM 容忍）。"""
    text = src[1:] if src.startswith("\ufeff") else src
    return parse_lua_table(_strip_lua_comments(text))


def _line_in_code(src: str, needle: str) -> int:
    code = _strip_lua_comments(src)
    idx = code.find(needle)
    return src.count("\n", 0, idx) + 1 if idx >= 0 else 1


def _line_of_assignment(src: str, key: str, value: str) -> int:
    code = _strip_lua_comments(src)
    rx = re.compile(
        rf"\b{re.escape(key)}\s*=\s*['\"]{re.escape(value)}['\"]")
    m = rx.search(code)
    return src.count("\n", 0, m.start()) + 1 if m else _line_in_code(src, value)


def _first_scale_unit_line(src: str) -> int:
    code = _strip_lua_comments(src)
    m = _SCALE_UNIT_RE.search(code)
    return src.count("\n", 0, m.start()) + 1 if m else 1


def _config_dir_of(rel: str) -> Path:
    p = Path(rel)
    return p.parent.parent if p.parent.name == "scenes" else p.parent


def _role_base_map(sources: dict[str, str], schema: dict) -> dict[str, tuple[str, str]]:
    out: dict[str, tuple[str, str]] = {}
    for rel, src in sources.items():
        header, _ = parse_lua_header(src)
        roles = header["roles"]
        if not roles:
            continue
        try:
            parsed = lr.parse_role_tokens(roles, schema)
        except lr.LuaRolesError:
            continue
        out[rel] = (parsed["form"], parsed["domain"])
    return out


def load_lua_closure_baseline(
    root: Path = Path(ROOT)) -> tuple[dict, str | None]:
    """读闭合只减基线 → (规范化基线, 失效原因)。坏格式一律返回原因串。"""
    path = Path(root) / LUA_CLOSURE_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{LUA_CLOSURE_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return {}, (f"基线文件读不出来：{LUA_CLOSURE_BASELINE_FILE}"
                    f"（{type(exc).__name__}: {exc}）")
    if not isinstance(data, dict):
        return {}, f"基线顶层不是 JSON 对象：{LUA_CLOSURE_BASELINE_FILE}"
    lists: dict[str, list[str]] = {}
    for key in ("unverified_external_models", "assets_without_sidecar"):
        value = data.get(key)
        if (not isinstance(value, list)
                or any(not isinstance(v, str) or not v for v in value)):
            return {}, f"基线缺字符串数组 `{key}`（格式不符）：{LUA_CLOSURE_BASELINE_FILE}"
        lists[key] = list(value)
    scale = data.get("config_scene_model_unit_scale_0.01")
    if not isinstance(scale, dict) or any(
            not isinstance(k, str) or isinstance(v, bool) or not isinstance(v, int) or v < 0
            for k, v in scale.items()):
        return {}, (f"基线 `config_scene_model_unit_scale_0.01` 必须是"
                    f"「文件 → 非负整数」：{LUA_CLOSURE_BASELINE_FILE}")
    material = data.get("material_styles")
    if isinstance(material, bool) or not isinstance(material, int) or material < 0:
        return {}, f"基线 `material_styles` 必须是非负整数：{LUA_CLOSURE_BASELINE_FILE}"
    return {
        "unverified_external_models": lists["unverified_external_models"],
        "assets_without_sidecar": lists["assets_without_sidecar"],
        "config_scene_model_unit_scale_0.01": {str(k): int(v) for k, v in scale.items()},
        "material_styles": int(material),
    }, None


def write_lua_closure_baseline() -> str:
    """按最近一次扫描到的实际存量重写闭合基线（收账）；返回写入路径。"""
    path = Path(ROOT) / LUA_CLOSURE_BASELINE_FILE
    data = {
        "_comment": LUA_CLOSURE_BASELINE_COMMENT,
        "unverified_external_models": list(_CLOSURE_ACTUAL.get("unverified_external_models", [])),
        "assets_without_sidecar": list(_CLOSURE_ACTUAL.get("assets_without_sidecar", [])),
        "config_scene_model_unit_scale_0.01": dict(
            _CLOSURE_ACTUAL.get("config_scene_model_unit_scale_0.01", {})),
        "material_styles": int(_CLOSURE_ACTUAL.get("material_styles", 0)),
    }
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return LUA_CLOSURE_BASELINE_FILE


def _scan_lua_closure(
    sources: dict[str, str],
    glb_assets: set[str],
    schema: dict,
    baseline: dict,
) -> tuple[list[Warning], dict[str, int], dict[str, object]]:
    """纯扫描：资产/脚本引用闭合 + material_styles / scale≈0.01 只减棘轮。

    输入全在内存（sources = 仓库相对路径 → 文本；glb_assets = `assets/*.glb` 相对路径集），
    scope_checks 用同一本体的合成输入做正反锚点；磁盘包装只负责收集输入与读写基线。
    """
    warnings: list[Warning] = []
    role_map = _role_base_map(sources, schema)
    notes = {
        "scene_files": 0, "model_refs": 0, "script_refs": 0, "cell_map_refs": 0,
        "doc_files": 0, "terrain_refs": 0, "placement_scripts": 0,
        "terrain_mesh_refs": 0, "project_files": 0, "project_scenes": 0,
        "assets": 0, "asset_sidecars": 0,
        "missing_external": 0, "missing_external_baseline": 0,
        "assets_without_sidecar": 0, "assets_without_sidecar_baseline": 0,
        "scale001": 0, "scale001_baseline": 0,
        "material_styles": 0, "material_styles_baseline": 0,
    }
    unverified_baseline = set(baseline.get("unverified_external_models", []))
    no_side_baseline = set(baseline.get("assets_without_sidecar", []))
    scale_baseline = {
        str(k): int(v) for k, v in
        baseline.get("config_scene_model_unit_scale_0.01", {}).items()}
    material_baseline = int(baseline.get("material_styles", 0))
    actual_missing: set[str] = set()
    actual_no_side: set[str] = set()
    scale_counts: dict[str, int] = {}

    def parse_owner(rel: str) -> dict | None:
        try:
            data = _parse_data_source(sources[rel])
        except (LuaParseError, AssertionError) as exc:
            warnings.append(Warning(rel, 1,
                f"Lua 资产闭合检查：解析失败（{exc}）——检查没有跑，不是没有问题", "error"))
            return None
        if not isinstance(data, dict):
            warnings.append(Warning(rel, 1,
                "Lua 资产闭合检查：顶层 return 不是命名表", "error"))
            return None
        return data

    def check_target(
        owner_rel: str, owner_src: str, field: str, value: str, target_rel: str,
        exp_form: str, exp_domain: str, line: int | None = None,
    ) -> None:
        at = line if line is not None else _line_in_code(owner_src, value)
        if target_rel not in sources:
            warnings.append(Warning(owner_rel, at,
                f"Lua 引用闭合：{field} = {value!r} 指向的 {target_rel} 在源树不存在", "error"))
            return
        actual = role_map.get(target_rel)
        if actual != (exp_form, exp_domain):
            actual_text = (f"{actual[0]} {actual[1]}" if actual
                           else "缺失或非法 --!role")
            warnings.append(Warning(owner_rel, at,
                f"Lua 引用闭合：{field} 的目标 {target_rel} 角色应为 "
                f"{exp_form} {exp_domain}，实际为 {actual_text}", "error"))

    def check_model_asset(
        owner_rel: str, owner_src: str, field: str, file_value: str,
        line: int | None = None,
    ) -> None:
        at = line if line is not None else _line_in_code(owner_src, file_value)
        if (not file_value.startswith("models/")
                or file_value.count("/") != 1 or not file_value.endswith(".glb")):
            warnings.append(Warning(owner_rel, at,
                f"Lua 引用闭合：{field} = {file_value!r} 必须形如 models/<name>.glb",
                "error"))
            return
        name = Path(file_value).name
        target = f"assets/{name}"
        if target in glb_assets:
            return
        actual_missing.add(name)
        if name not in unverified_baseline:
            warnings.append(Warning(owner_rel, at,
                f"Lua 资产引用闭合：{field} = {file_value!r} 在源树找不到 {target}"
                "（未登记的新资产必须补 glb/sidecar，不是来基线登记额度）", "error"))

    # 1) 场景档（config scene + 旧式 config engine scene.lua）：模型/脚本/cell_map/scale 投影
    scene_files: list[str] = []
    for rel in sorted(sources):
        base = role_map.get(rel)
        if base == ("config", "scene") or (
                base == ("config", "engine") and Path(rel).name == "scene.lua"):
            scene_files.append(rel)
    notes["scene_files"] = len(scene_files)
    if not scene_files:
        warnings.append(Warning(LUA_ROLE_DOC_ANCHOR, 0,
            "Lua 资产闭合检查**未执行**：扫描到 0 份场景档——这不是「没有悬空引用」", "error"))
    for rel in scene_files:
        data = parse_owner(rel)
        if data is None:
            continue
        src = sources[rel]
        entities = data.get("entities")
        if isinstance(entities, list):
            for ent in entities:
                if not isinstance(ent, dict) or ent.get("type") != "model":
                    continue
                file_value = ent.get("file")
                if isinstance(file_value, str) and file_value:
                    notes["model_refs"] += 1
                    check_model_asset(rel, src, "entities[].file", file_value,
                        _line_of_assignment(src, "file", file_value))
                scale = ent.get("scale")
                if (isinstance(scale, (int, float)) and not isinstance(scale, bool)
                        and abs(float(scale) - 0.01) <= 1e-9):
                    scale_counts[rel] = scale_counts.get(rel, 0) + 1
        for key, (exp_form, exp_domain) in (
                ("play", ("script", "play")),
                ("physics", ("script", "physics"))):
            block = data.get(key)
            if not isinstance(block, dict):
                continue
            script = block.get("script")
            if not isinstance(script, str) or not script:
                continue
            notes["script_refs"] += 1
            target = posixpath.normpath("kdx/" + script)
            check_target(rel, src, f"{key}.script", script, target,
                exp_form, exp_domain)
        cell_map = data.get("cell_map")
        if isinstance(cell_map, str) and cell_map:
            notes["cell_map_refs"] += 1
            target = posixpath.normpath((_config_dir_of(rel) / cell_map).as_posix())
            check_target(rel, src, "cell_map", cell_map, target, "doc", "level")

    # 2) doc level：terrain_source → sidecar terrain；Placement.script → script entity
    doc_files = [rel for rel, base in role_map.items() if base == ("doc", "level")]
    notes["doc_files"] = len(doc_files)
    for rel in sorted(doc_files):
        data = parse_owner(rel)
        if data is None:
            continue
        src = sources[rel]
        terrain = data.get("terrain_source")
        if isinstance(terrain, str) and terrain:
            notes["terrain_refs"] += 1
            target = posixpath.normpath((Path(rel).parent / terrain).as_posix())
            check_target(rel, src, "terrain_source", terrain, target,
                "sidecar", "terrain", _line_of_assignment(src, "terrain_source", terrain))
        placements = data.get("placements")
        if isinstance(placements, list):
            for placement in placements:
                if not isinstance(placement, dict):
                    continue
                script = placement.get("script")
                if not isinstance(script, str) or not script:
                    continue
                notes["placement_scripts"] += 1
                if script.startswith("data/scripts/"):
                    target = posixpath.normpath(
                        (Path(rel).parent.parent / script).as_posix())
                else:
                    target = posixpath.normpath("kdx/" + script)
                check_target(rel, src, "Placement.script", script, target,
                    "script", "entity")

    # 3) sidecar terrain：mesh → assets/<name>.glb
    terrain_files = [
        rel for rel, base in role_map.items() if base == ("sidecar", "terrain")]
    for rel in sorted(terrain_files):
        data = parse_owner(rel)
        if data is None:
            continue
        mesh = data.get("mesh")
        if isinstance(mesh, str) and mesh:
            notes["terrain_mesh_refs"] += 1
            check_model_asset(rel, sources[rel], "mesh", mesh,
                _line_of_assignment(sources[rel], "mesh", mesh))

    # 4) config project：scenes[] → scenes/<id>.lua（config scene）
    project_files = [
        rel for rel, base in role_map.items() if base == ("config", "project")]
    notes["project_files"] = len(project_files)
    for rel in sorted(project_files):
        data = parse_owner(rel)
        if data is None:
            continue
        src = sources[rel]
        scenes = data.get("scenes")
        if not isinstance(scenes, list):
            warnings.append(Warning(rel, 1,
                "Lua 引用闭合：config project 缺 `scenes[]` 表", "error"))
            continue
        for entry in scenes:
            if not isinstance(entry, dict) or not isinstance(entry.get("id"), str) or not entry["id"]:
                warnings.append(Warning(rel, 1,
                    "Lua 引用闭合：config project `scenes[]` 条目缺字符串 `id`", "error"))
                continue
            sid = entry["id"]
            notes["project_scenes"] += 1
            target = posixpath.normpath(
                (Path(rel).parent / "scenes" / f"{sid}.lua").as_posix())
            check_target(rel, src, f"project.scenes[{sid}]", f"scenes/{sid}.lua",
                target, "config", "scene", _line_of_assignment(src, "id", sid))

    # 5) assets/*.glb ↔ assets/*.kdx.lua 一对一（孤儿 sidecar 必红；缺 sidecar 走基线）
    asset_glbs = {
        rel for rel in glb_assets
        if rel.startswith("assets/") and rel.count("/") == 1 and rel.endswith(".glb")}
    asset_sidecars = {
        rel for rel in sources
        if rel.startswith("assets/") and rel.count("/") == 1
        and rel.endswith(".kdx.lua")}
    notes["assets"] = len(asset_glbs)
    notes["asset_sidecars"] = len(asset_sidecars)
    for rel in sorted(asset_sidecars):
        if role_map.get(rel) != ("sidecar", "asset"):
            warnings.append(Warning(rel, 1,
                "资产闭合：assets/*.kdx.lua 的角色必须是 `sidecar asset`", "error"))
    for rel in sorted(asset_glbs):
        name = Path(rel).name
        sidecar = f"assets/{Path(name).stem}.kdx.lua"
        if sidecar not in asset_sidecars:
            actual_no_side.add(name)
            if name not in no_side_baseline:
                warnings.append(Warning(rel, 0,
                    f"资产闭合：assets/{name} 缺同名 sidecar {sidecar}"
                    "（存量资产请登记只减基线；新资产必须显式登记 sidecar）", "error"))
    for rel in sorted(asset_sidecars):
        stem = rel[len("assets/"):-len(".kdx.lua")]
        glb = f"assets/{stem}.glb"
        if glb not in asset_glbs:
            warnings.append(Warning(rel, 1,
                f"资产闭合：孤儿 sidecar {rel} 找不到同名 {glb}", "error"))

    # 6) 债-161 纯棘轮投影 ①：material_styles 非注释 0 处（基线 0）
    material_hits: list[tuple[str, int]] = []
    for rel, src in sorted(sources.items()):
        masked = _mask_lua_strings(_strip_lua_comments(src))
        for m in re.finditer(r"\bmaterial_styles\b", masked):
            material_hits.append((rel, _line_of(src, m.start())))
    notes["material_styles"] = len(material_hits)
    notes["material_styles_baseline"] = material_baseline
    if len(material_hits) > material_baseline:
        for rel, line in material_hits:
            warnings.append(Warning(rel, line,
                "债-161 可机械化投影：非注释代码里出现 `material_styles` 键/引用"
                "（该名称 pattern 路由已整路删除；基线 0，处置是删掉它，不是登记额度）",
                "error"))
    elif len(material_hits) < material_baseline:
        warnings.append(Warning(LUA_CLOSURE_BASELINE_FILE, 0,
            f"Lua 闭合基线 `material_styles` 可下调 {len(material_hits)} < "
            f"{material_baseline}——用 `{LUA_CLOSURE_UPDATE_CMD}` 收账"))

    # 7) 债-161 纯棘轮投影 ②：config 场景 type="model" 且 scale≈0.01（单位修正）只减基线
    total_scale = sum(scale_counts.values())
    notes["scale001"] = total_scale
    notes["scale001_baseline"] = sum(scale_baseline.values())
    for rel in sorted(set(scale_counts) | set(scale_baseline)):
        cur = scale_counts.get(rel, 0)
        base = scale_baseline.get(rel, 0)
        if cur > base:
            line = _first_scale_unit_line(sources.get(rel, ""))
            for _ in range(cur - base):
                warnings.append(Warning(rel, line,
                    "债-161 可机械化投影：config 场景 type=\"model\" 仍以 scale≈0.01 "
                    "做厘米→米单位修正（实例变换不该承载资产单位；应归资产 sidecar "
                    "unitScale，基线只准降不准升）", "error"))
        elif cur < base:
            warnings.append(Warning(rel, 0,
                f"Lua 闭合基线 unitScale 投影可下调 {cur} < {base}——用 "
                f"`{LUA_CLOSURE_UPDATE_CMD}` 收账"))

    # 8) 集合型基线：只准降不准升（新增按未登记处理）；收敛后提示收账
    notes["missing_external"] = len(actual_missing)
    notes["missing_external_baseline"] = len(unverified_baseline)
    notes["assets_without_sidecar"] = len(actual_no_side)
    notes["assets_without_sidecar_baseline"] = len(no_side_baseline)
    for name in sorted(unverified_baseline - actual_missing):
        warnings.append(Warning(LUA_CLOSURE_BASELINE_FILE, 0,
            f"Lua 闭合基线 `unverified_external_models` 仍记 {name}，但 assets/{name} "
            f"已在源树出现——用 `{LUA_CLOSURE_UPDATE_CMD}` 收账"))
    for name in sorted(no_side_baseline - actual_no_side):
        warnings.append(Warning(LUA_CLOSURE_BASELINE_FILE, 0,
            f"Lua 闭合基线 `assets_without_sidecar` 仍记 {name}，但同名 sidecar "
            f"已在源树出现——用 `{LUA_CLOSURE_UPDATE_CMD}` 收账"))

    actual = {
        "unverified_external_models": sorted(actual_missing),
        "assets_without_sidecar": sorted(actual_no_side),
        "config_scene_model_unit_scale_0.01": dict(sorted(scale_counts.items())),
        "material_styles": len(material_hits),
    }
    return warnings, notes, actual


def lua_closure_checks() -> list[Warning]:
    """磁盘包装：收集全仓 `.lua` + `assets/*.glb`，跑引用闭合与债-161 投影。"""
    schema = lr.load_schema()
    files = _scan_lua_files()
    sources: dict[str, str] = {}
    warnings: list[Warning] = []
    if not files:
        warnings.append(Warning(LUA_ROLES_SCHEMA_FILE, 0,
            "Lua 资产闭合检查**未执行**：扫描面为空——这不是「没有悬空引用」", "error"))
    for rel in files:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            warnings.append(Warning(rel, 0, "Lua 文件读不到（闭合检查扫描面）", "error"))
            continue
        sources[rel] = src
    glb_assets: set[str] = set()
    assets_dir = Path(ROOT) / "assets"
    if assets_dir.is_dir():
        for p in assets_dir.iterdir():
            if p.is_file() and p.suffix == ".glb":
                glb_assets.add(f"assets/{p.name}")
    baseline, err = load_lua_closure_baseline()
    if err:
        _CLOSURE_NOTES.clear()
        return warnings + [Warning(LUA_CLOSURE_BASELINE_FILE, 0,
            f"Lua 资产闭合检查无法执行：{err}——此时「0 警告」不代表没有悬空引用", "error")]
    found, notes, actual = _scan_lua_closure(sources, glb_assets, schema, baseline)
    warnings.extend(found)
    _CLOSURE_NOTES.clear()
    _CLOSURE_NOTES.update(notes)
    _CLOSURE_ACTUAL.clear()
    _CLOSURE_ACTUAL.update(actual)
    return warnings


def lua_closure_readout() -> str:
    if not _CLOSURE_NOTES:
        return ""
    n = _CLOSURE_NOTES
    return (f"场景 {n['scene_files']} / 模型引用 {n['model_refs']} / "
            f"外部模型 {n['missing_external']}（基线 {n['missing_external_baseline']}） / "
            f"assets {n['assets']} / 侧车缺失 {n['assets_without_sidecar']}"
            f"（基线 {n['assets_without_sidecar_baseline']}） / "
            f"scale0.01 {n['scale001']}（基线 {n['scale001_baseline']}） / "
            f"material_styles {n['material_styles']}（基线 {n['material_styles_baseline']}）")


# ─── 射程锚点（合成输入喂规则本体，不进盘）────────────────────────────────────

_ROLE_ANCHORS: tuple[tuple[str, str, str, bool, str | None], ...] = (
    ("缺 --!role 必须报", "configs/scene.lua", "return {}\n", True, "缺少 `--!role`"),
    ("未知头指令必须报", "configs/scene.lua", "--!bogus\n--!role config engine\nreturn {}\n",
     True, "unknown header directive"),
    ("重复 --!role 必须报", "configs/scene.lua",
     "--!role config engine\n--!role config scene\nreturn {}\n", True, "duplicate"),
    ("非法组合必须报", "configs/scene.lua", "--!role script engine\nreturn {}\n",
     True, "不在封闭合法组合表"),
    ("角色与路径不符必须报", "configs/scene.lua", "--!role plan render\nreturn {}\n",
     True, "规范路径"),
    ("合法 plan base 放行", "kdx/data/plans/base/x.lua",
     "--!role plan base\nreturn {}\n", False, None),
    ("plan render 角色写在 base 路径必须报规范路径", "kdx/data/plans/base/x.lua",
     "--!role plan render\nreturn {}\n", True, "规范路径"),
    ("plan stylized 角色写在 base 路径必须报规范路径", "kdx/data/plans/base/x.lua",
     "--!role plan stylized\nreturn {}\n", True, "规范路径"),
    ("合法 plan stylized 放行", "kdx/data/plans/stylized/x.lua",
     "--!role plan stylized\nreturn {}\n", False, None),
    ("plan base 角色写在 stylized 路径必须报规范路径", "kdx/data/plans/stylized/x.lua",
     "--!role plan base\nreturn {}\n", True, "规范路径"),
    ("plan render 角色写在 plans 根目录放行", "kdx/data/plans/x.lua",
     "--!role plan render\nreturn {}\n", False, None),
    ("非字面量 import 必须报", "kdx/data/scripts/play_x.lua",
     "--!role experimental script play\nimport(name)\n", True, "字符串字面量"),
    ("数据档调用运行时 FFI 必须报", "configs/scene.lua",
     "--!role config engine\nreturn { x = log(\"hi\") }\n", True, "禁止调用运行时宿主 FFI"),
    ("合法 config engine 放行", "configs/scene.lua",
     "--!role config engine\nreturn {}\n", False, None),
    ("合法 experimental config render 放行", "kdx/data/presets/procedural_presets.lua",
     "--!role experimental config render\nreturn {}\n", False, None),
    ("合法 script literal import 放行", "kdx/data/scripts/play_x.lua",
     "--!role experimental script play\nlocal m = import(\"shared\")\n", False, None),
)


def lua_role_scope_checks() -> list[Warning]:
    out: list[Warning] = []
    try:
        schema = lr.load_schema()
    except lr.LuaRolesError as exc:
        return [Warning(LUA_ROLES_SCHEMA_FILE, 0,
            f"Lua 角色表读不到，规则无法自检：{exc}", "error")]
    for name, rel, src, want, token in _ROLE_ANCHORS:
        ws = _scan_role_file(rel, src, schema)
        if want and not any(w.severity == "error" and token and token in w.msg for w in ws):
            out.append(Warning(LUA_ROLE_DOC_ANCHOR, 0,
                f"Lua 角色规则锚点失效：「{name}」没报出 {token!r}——规则静默失效", "error"))
        if not want and any(w.severity == "error" for w in ws):
            out.append(Warning(LUA_ROLE_DOC_ANCHOR, 0,
                f"Lua 角色规则锚点失效：「{name}」误报 {ws[0].msg}", "error"))
    for name, kwargs, want, token in _CLOSURE_ANCHORS:
        ws = _closure_anchor_scan(**kwargs)
        if want and not any(w.severity == "error" and token and token in w.msg for w in ws):
            out.append(Warning(LUA_ROLE_DOC_ANCHOR, 0,
                f"Lua 资产闭合规则锚点失效：「{name}」没报出 {token!r}——规则静默失效", "error"))
        if not want and any(w.severity == "error" for w in ws):
            out.append(Warning(LUA_ROLE_DOC_ANCHOR, 0,
                f"Lua 资产闭合规则锚点失效：「{name}」误报 {ws[0].msg}", "error"))
    if not (Path(ROOT) / LUA_ROLES_GENERATED_FILE).is_file():
        out.append(Warning(LUA_ROLES_GENERATED_FILE, 0,
            "Lua 角色生成物不存在（跑 just lua-roles）", "error"))
    return out


# ─── M4 闭合规则锚点（合成输入喂 _scan_lua_closure，不写盘）──────────────────────

def _closure_scene(body_extra: str = "", entity_tail: str = "") -> str:
    return (
        "--!role config scene\nreturn {\n"
        f'  entities = {{ {{ type = "model", file = "models/Fox.glb"{entity_tail} }} }},\n'
        f"{body_extra}"
        "}\n")


def _closure_anchor_scan(
    *, scene: str | None = None, extra: dict[str, str] | None = None,
    glbs: set[str] | None = None, baseline: dict | None = None,
    sidecar: bool = True,
) -> list[Warning]:
    sources = {
        "configs/scenes/t.lua": scene if scene is not None else _closure_scene(),
    }
    if sidecar:
        sources["assets/Fox.kdx.lua"] = "--!role sidecar asset\nreturn {}\n"
    if extra:
        sources.update(extra)
    base = {
        "unverified_external_models": [],
        "assets_without_sidecar": [],
        "config_scene_model_unit_scale_0.01": {},
        "material_styles": 0,
    }
    if baseline:
        base.update(baseline)
    found, _notes, _actual = _scan_lua_closure(
        sources, {"assets/Fox.glb"} if glbs is None else set(glbs),
        lr.load_schema(), base)
    return found


_CLOSURE_ANCHORS: tuple[tuple[str, dict, bool, str | None], ...] = (
    ("合法闭合夹具放行", {}, False, None),
    ("悬空模型引用必须报",
     {"scene": _closure_scene(entity_tail='').replace("Fox.glb", "Missing.glb")},
     True, "assets/Missing.glb"),
    ("基线登记的外部模型放行",
     {"scene": _closure_scene().replace("Fox.glb", "Missing.glb"),
      "baseline": {"unverified_external_models": ["Missing.glb"]}},
     False, None),
    ("资产缺 sidecar 未登记必须报",
     {"sidecar": False}, True, "缺同名 sidecar"),
    ("基线登记的缺 sidecar 资产放行",
     {"sidecar": False, "baseline": {"assets_without_sidecar": ["Fox.glb"]}},
     False, None),
    ("孤儿 sidecar 必须报",
     {"extra": {"assets/Ghost.kdx.lua": "--!role sidecar asset\nreturn {}\n"}},
     True, "孤儿 sidecar"),
    ("play.script 目标角色错配必须报",
     {"scene": _closure_scene(
         '  play = { script = "data/scripts/x.lua" },\n'),
      "extra": {"kdx/data/scripts/x.lua": "--!role script physics\nreturn {}\n"}},
     True, "script play"),
    ("physics.script 目标角色错配必须报",
     {"scene": _closure_scene(
         '  physics = { script = "data/scripts/y.lua" },\n'),
      "extra": {"kdx/data/scripts/y.lua": "--!role script play\nreturn {}\n"}},
     True, "script physics"),
    ("doc terrain_source 目标角色错配必须报",
     {"extra": {
         "qa/configs/t/data/cell_map.lua":
             '--!role doc level\nreturn { terrain_source = "terrain.kdx.lua" }\n',
         "qa/configs/t/data/terrain.kdx.lua":
             "--!role config scene\nreturn {}\n"}},
     True, "sidecar terrain"),
    ("Placement.script 目标角色错配必须报",
     {"extra": {
         "qa/configs/t/data/cell_map.lua":
             '--!role doc level\nreturn { placements = { { id = 1, script = "data/scripts/x.lua" } } }\n',
         "qa/configs/t/data/scripts/x.lua":
             "--!role script play\nreturn {}\n"}},
     True, "script entity"),
    ("project.scenes 悬空目标必须报",
     {"extra": {
         "qa/configs/t/project.lua":
             '--!role config project\nreturn { scenes = { { id = "main" } } }\n'}},
     True, "scenes/main.lua"),
    ("material_styles 代码出现必须报",
     {"scene": _closure_scene("  material_styles = {},\n")},
     True, "material_styles"),
    ("material_styles 仅注释/字符串放行",
     {"scene": _closure_scene('  -- material_styles = {}\n  note = "material_styles",\n')},
     False, None),
    ("config 场景 scale≈0.01 未登记必须报",
     {"scene": _closure_scene(entity_tail=", scale = 0.01")},
     True, "scale≈0.01"),
    ("基线登记的 scale≈0.01 放行",
     {"scene": _closure_scene(entity_tail=", scale = 0.01"),
      "baseline": {"config_scene_model_unit_scale_0.01": {"configs/scenes/t.lua": 1}}},
     False, None),
    ("scale≈0.01 超基线必须报",
     {"scene": (
         "--!role config scene\nreturn {\n  entities = {\n"
         '    { type = "model", file = "models/Fox.glb", scale = 0.01 },\n'
         '    { type = "model", file = "models/Fox.glb", scale = 0.01 },\n'
         "  },\n}\n"),
      "baseline": {"config_scene_model_unit_scale_0.01": {"configs/scenes/t.lua": 1}}},
     True, "scale≈0.01"),
    ("terrain sidecar mesh 悬空必须报",
     {"extra": {
         "qa/configs/t/data/terrain.kdx.lua":
             '--!role sidecar terrain\nreturn { mesh = "models/village_terrain.glb" }\n'}},
     True, "assets/village_terrain.glb"),
    ("terrain sidecar mesh 基线登记放行",
     {"extra": {
         "qa/configs/t/data/terrain.kdx.lua":
             '--!role sidecar terrain\nreturn { mesh = "models/village_terrain.glb" }\n'},
      "baseline": {"unverified_external_models": ["village_terrain.glb"]}},
     False, None),
)
