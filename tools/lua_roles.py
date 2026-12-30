#!/usr/bin/env python3
"""lua_roles —— `.lua` 角色表单源 `kdx/lua_roles.lua` 的校验与 C++ 生成器（stdlib-only）。

单一真相源：`kdx/lua_roles.lua`。本脚本同时服务两类消费者：
  * 生成 `kdx/generated/lua_roles_generated.cppm`（C++ 运行期宿主消费）；
  * 供 `tools/checks/rules_lua.py` 导入 schema / 路径匹配（静态门禁吃同一份表）。

用法：
  python tools/lua_roles.py          重新生成 C++ 生成物
  python tools/lua_roles.py --check  重新生成并与已提交生成物逐字节比对（进 tools-check）
"""

from __future__ import annotations

import argparse
import difflib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCHEMA_FILE = "kdx/lua_roles.lua"
GENERATED_FILE = "kdx/generated/lua_roles_generated.cppm"
EXPERIMENTAL_TOKEN = "experimental"

# 共用既有 schema 数据子集解析器（规则与生成器不各写一份解析器）
sys.path.insert(0, str(ROOT / "tools" / "checks"))
try:
    from rules_rpc import LuaParseError, parse_lua_table  # type: ignore
except Exception as exc:  # noqa: BLE001 - 失效必须出声
    raise SystemExit(f"lua_roles: 无法载入 Lua 数据解析器：{exc}") from exc


class LuaRolesError(Exception):
    """角色表结构非法 / 路径表损坏。"""


def _read_schema_text(root: Path) -> str:
    path = root / SCHEMA_FILE
    try:
        return path.read_text(encoding="utf-8")
    except OSError as exc:
        raise LuaRolesError(f"{SCHEMA_FILE} 读不到：{exc}") from exc


def load_schema(root: Path = ROOT) -> dict:
    """读并校验 `kdx/lua_roles.lua`；任何结构缺口都抛 LuaRolesError（不返回空表）。"""
    text = _read_schema_text(root)
    try:
        data = parse_lua_table(text)
    except LuaParseError as exc:
        raise LuaRolesError(f"{SCHEMA_FILE} 解析失败：{exc}") from exc
    if not isinstance(data, dict):
        raise LuaRolesError(f"{SCHEMA_FILE} 根表必须是命名表")
    if data.get("experimental_token") != EXPERIMENTAL_TOKEN:
        raise LuaRolesError(
            f"{SCHEMA_FILE} experimental_token 必须是 {EXPERIMENTAL_TOKEN!r}")
    forms = data.get("forms")
    domains = data.get("domains")
    tuples = data.get("tuples")
    if (not isinstance(forms, list) or not forms
            or any(not isinstance(v, str) or not v for v in forms)):
        raise LuaRolesError(f"{SCHEMA_FILE} forms 必须是非空字符串数组")
    if (not isinstance(domains, list) or not domains
            or any(not isinstance(v, str) or not v for v in domains)):
        raise LuaRolesError(f"{SCHEMA_FILE} domains 必须是非空字符串数组")
    if len(set(forms)) != len(forms) or len(set(domains)) != len(domains):
        raise LuaRolesError(f"{SCHEMA_FILE} forms/domains 有重复词")
    if not isinstance(tuples, list) or not tuples:
        raise LuaRolesError(f"{SCHEMA_FILE} tuples 必须是非空数组")
    seen: set[tuple[str, str]] = set()
    normalized: list[dict] = []
    for i, item in enumerate(tuples):
        if not isinstance(item, dict):
            raise LuaRolesError(f"{SCHEMA_FILE} tuples[{i}] 必须是命名表")
        form = item.get("form")
        domain = item.get("domain")
        if form not in forms or domain not in domains:
            raise LuaRolesError(
                f"{SCHEMA_FILE} tuples[{i}] 的 ({form!r}, {domain!r}) 不在词表里")
        key = (form, domain)
        if key in seen:
            raise LuaRolesError(f"{SCHEMA_FILE} tuples[{i}] 重复基础元组 {form} {domain}")
        seen.add(key)
        paths = item.get("paths")
        excludes = item.get("excludes", [])
        if (not isinstance(paths, list) or not paths
                or any(not isinstance(v, str) or not v for v in paths)):
            raise LuaRolesError(f"{SCHEMA_FILE} tuples[{i}] 的 paths 必须是非空字符串数组")
        if (not isinstance(excludes, list)
                or any(not isinstance(v, str) or not v for v in excludes)):
            raise LuaRolesError(f"{SCHEMA_FILE} tuples[{i}] 的 excludes 必须是字符串数组")
        normalized.append({
            "form": form,
            "domain": domain,
            "paths": paths,
            "excludes": excludes,
            "loader": str(item.get("loader", "")),
            "note": str(item.get("note", "")),
        })
    return {
        "version": data.get("version"),
        "experimental_token": EXPERIMENTAL_TOKEN,
        "forms": forms,
        "domains": domains,
        "tuples": normalized,
    }


# ---------------------------------------------------------------- 路径匹配（规则与锚点共用）

def _glob_regex(pattern: str) -> re.Pattern[str]:
    out = ["^"]
    i = 0
    while i < len(pattern):
        if pattern.startswith("**/", i):
            out.append("(?:.*/)?")
            i += 3
            continue
        if pattern.startswith("**", i):
            out.append(".*")
            i += 2
            continue
        ch = pattern[i]
        if ch == "*":
            out.append("[^/]*")
        elif ch == "?":
            out.append("[^/]")
        else:
            out.append(re.escape(ch))
        i += 1
    out.append("$")
    return re.compile("".join(out))


_GLOB_CACHE: dict[str, re.Pattern[str]] = {}


def glob_match(rel: str, pattern: str) -> bool:
    """仓库相对 POSIX 路径是否匹配单条 glob（`*` 不跨 `/`，`**` 跨段）。"""
    rx = _GLOB_CACHE.get(pattern)
    if rx is None:
        rx = _glob_regex(pattern)
        _GLOB_CACHE[pattern] = rx
    return rx.match(rel) is not None


def tuple_matches_path(entry: dict, rel: str) -> bool:
    """路径是否属于该基础元组的规范面（先看 excludes）。"""
    if any(glob_match(rel, pat) for pat in entry.get("excludes", [])):
        return False
    return any(glob_match(rel, pat) for pat in entry.get("paths", []))


def find_tuple(schema: dict, form: str, domain: str) -> dict | None:
    for entry in schema["tuples"]:
        if entry["form"] == form and entry["domain"] == domain:
            return entry
    return None


def find_tuple_for_path(schema: dict, rel: str) -> list[dict]:
    return [entry for entry in schema["tuples"] if tuple_matches_path(entry, rel)]


def parse_role_tokens(tokens: list[str], schema: dict | None = None) -> dict:
    """规范词序列 → {form, domain, experimental}；非法抛 LuaRolesError。"""
    if schema is None:
        schema = load_schema()
    if len(tokens) == 2:
        experimental = False
        form, domain = tokens
    elif len(tokens) == 3 and tokens[0] == schema["experimental_token"]:
        experimental = True
        form, domain = tokens[1], tokens[2]
    else:
        raise LuaRolesError(
            f"非法角色头（应为 `<form> <domain>` 或 `experimental <form> <domain>`，规范序）："
            f"{' '.join(tokens)}")
    if form not in schema["forms"]:
        raise LuaRolesError(f"未知角色形态 '{form}'")
    if domain not in schema["domains"]:
        raise LuaRolesError(f"未知角色域 '{domain}'")
    entry = find_tuple(schema, form, domain)
    if entry is None:
        raise LuaRolesError(f"不在封闭合法组合表里的角色：{' '.join(tokens)}")
    return {"form": form, "domain": domain, "experimental": experimental}


def canonical_tokens(form: str, domain: str, experimental: bool) -> list[str]:
    return ([EXPERIMENTAL_TOKEN] if experimental else []) + [form, domain]


# ---------------------------------------------------------------- C++ 生成

def _cpp_str(value: str) -> str:
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _constant_name(form: str, domain: str) -> str:
    def cap(word: str) -> str:
        return word[:1].upper() + word[1:]

    return "kLuaRole" + cap(form) + cap(domain)


def render_cpp(schema: dict) -> str:
    forms = schema["forms"]
    domains = schema["domains"]
    tuples = schema["tuples"]
    lines: list[str] = []
    lines += [
        "// Auto-generated by tools/lua_roles.py from kdx/lua_roles.lua — DO NOT EDIT",
        "//",
        "// 唯一真相源 = `kdx/lua_roles.lua`（改它然后跑 `just lua-roles`）。",
        "//",
        "// 角色 = 可选的 `experimental` 前缀 + 封闭的 `(form, domain)` 基础元组；",
        "// `experimental` 是正交可见性标志（不对外承诺的一过性实验品），",
        "// 运行期宿主按基础 `(form, domain)` 匹配。",
        "export module lua_roles_generated;",
        "",
        "import kdxstd;",
        "",
        "namespace Knodax {",
        "",
        "/** 角色形态（唯一列表面）；新增档必须同步 `kdx/lua_roles.lua`。 */",
        "export enum class LuaRoleForm {",
    ]
    for form in forms:
        lines.append(f"    {form},")
    lines += [
        "};",
        "",
        "/** 角色归属域。 */",
        "export enum class LuaRoleDomain {",
    ]
    for domain in domains:
        lines.append(f"    {domain},")
    lines += [
        "};",
        "",
        "/** 一条角色声明：基础 `(form, domain)` + 正交 `experimental` 标志。 */",
        "export struct LuaRole {",
        "    LuaRoleForm form;",
        "    LuaRoleDomain domain;",
        "    bool experimental = false;",
        "};",
        "",
        "/** 一条合法基础元组的生成物记录（顺序 = schema 顺序）。 */",
        "export struct LuaRoleTuple {",
        "    LuaRole role;",
        "    std::string_view form;",
        "    std::string_view domain;",
        "};",
        "",
        "export inline constexpr std::array<LuaRoleTuple, "
        f"{len(tuples)}> kLuaRoleTuples{{{{",
    ]
    for entry in tuples:
        form, domain = entry["form"], entry["domain"]
        lines.append(
            f"    {{LuaRole{{LuaRoleForm::{form}, LuaRoleDomain::{domain}, false}}, "
            f"{_cpp_str(form)}, {_cpp_str(domain)}}},")
    lines += [
        "}};",
        "",
    ]
    for entry in tuples:
        form, domain = entry["form"], entry["domain"]
        lines.append(
            f"export inline constexpr LuaRole {_constant_name(form, domain)}"
            f"{{LuaRoleForm::{form}, LuaRoleDomain::{domain}, false}};")
    lines += [
        "",
        "export inline constexpr std::string_view luaRoleFormName(LuaRoleForm form) {",
        "    switch (form) {",
    ]
    for form in forms:
        lines.append(f"        case LuaRoleForm::{form}: return {_cpp_str(form)};")
    lines += [
        "    }",
        '    return "?";',
        "}",
        "",
        "export inline constexpr std::string_view luaRoleDomainName(LuaRoleDomain domain) {",
        "    switch (domain) {",
    ]
    for domain in domains:
        lines.append(f"        case LuaRoleDomain::{domain}: return {_cpp_str(domain)};")
    lines += [
        "    }",
        '    return "?";',
        "}",
        "",
        "export inline constexpr std::optional<LuaRoleForm> parseLuaRoleForm(",
        "    std::string_view name) {",
    ]
    for form in forms:
        lines.append(
            f"    if (name == {_cpp_str(form)}) return LuaRoleForm::{form};")
    lines += [
        "    return std::nullopt;",
        "}",
        "",
        "export inline constexpr std::optional<LuaRoleDomain> parseLuaRoleDomain(",
        "    std::string_view name) {",
    ]
    for domain in domains:
        lines.append(
            f"    if (name == {_cpp_str(domain)}) return LuaRoleDomain::{domain};")
    lines += [
        "    return std::nullopt;",
        "}",
        "",
        "export inline bool luaRoleIsLegalBase(LuaRoleForm form, LuaRoleDomain domain) {",
        "    for (const LuaRoleTuple& entry : kLuaRoleTuples) {",
        "        if (entry.role.form == form && entry.role.domain == domain)",
        "            return true;",
        "    }",
        "    return false;",
        "}",
        "",
        "/** 规范词序列（接受 2 词或 `experimental <form> <domain>` 3 词规范序）→ LuaRole。 */",
        "export inline std::optional<LuaRole> parseLuaRoleTokens(",
        "    std::span<const std::string> tokens) {",
        "    bool experimental = false;",
        "    std::size_t offset = 0;",
        f"    if (!tokens.empty() && tokens.front() == {_cpp_str(EXPERIMENTAL_TOKEN)}) {{",
        "        experimental = true;",
        "        offset = 1;",
        "    }",
        "    if (tokens.size() != offset + 2)",
        "        return std::nullopt;",
        "    const auto form = parseLuaRoleForm(tokens[offset]);",
        "    const auto domain = parseLuaRoleDomain(tokens[offset + 1]);",
        "    if (!form || !domain || !luaRoleIsLegalBase(*form, *domain))",
        "        return std::nullopt;",
        "    return LuaRole{*form, *domain, experimental};",
        "}",
        "",
        "export inline std::string luaRoleCanonicalText(const LuaRole& role) {",
        "    std::string out;",
        "    if (role.experimental) {",
        f"        out = {_cpp_str(EXPERIMENTAL_TOKEN)};",
        "        out.push_back(' ');",
        "    }",
        "    out += luaRoleFormName(role.form);",
        "    out.push_back(' ');",
        "    out += luaRoleDomainName(role.domain);",
        "    return out;",
        "}",
        "",
        "export inline std::string luaRoleTokensText(std::span<const std::string> tokens) {",
        "    std::string out;",
        "    for (const std::string& token : tokens) {",
        "        if (!out.empty()) out.push_back(' ');",
        "        out += token;",
        "    }",
        "    return out;",
        "}",
        "",
        "/** 实际 header.roles 与期望基础角色是否匹配；nullopt = 放行，非空 = 拒绝原因。 */",
        "export inline std::optional<std::string> luaRoleMismatchReason(",
        "    const LuaRole& expected, std::span<const std::string> actual_tokens) {",
        "    const std::string expected_text = luaRoleCanonicalText(expected);",
        "    if (actual_tokens.empty())",
        '        return "missing --!role directive (expected: --!role " + expected_text + ")";',
        "    const auto actual = parseLuaRoleTokens(actual_tokens);",
        "    if (!actual) {",
        "        return \"invalid --!role directive '\" + luaRoleTokensText(actual_tokens)",
        "            + \"' (expected: --!role \" + expected_text + \")\";",
        "    }",
        "    if (actual->form != expected.form || actual->domain != expected.domain) {",
        "        return \"role '\" + luaRoleCanonicalText(*actual) + \"' does not match expected '\"",
        "            + expected_text + \"'\";",
        "    }",
        "    return std::nullopt;",
        "}",
        "",
        "}  // namespace Knodax",
        "",
    ]
    return "\n".join(lines)


def check_or_write(root: Path = ROOT, check: bool = False) -> int:
    try:
        schema = load_schema(root)
        rendered = render_cpp(schema)
    except LuaRolesError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    target = root / GENERATED_FILE
    if check:
        if not target.is_file():
            print(f"error: 生成物缺失：{GENERATED_FILE}（跑 just lua-roles）", file=sys.stderr)
            return 1
        current = target.read_text(encoding="utf-8")
        if current == rendered:
            print(f"[lua-roles] {GENERATED_FILE} 与 {SCHEMA_FILE} 一致 "
                  f"（{len(schema['tuples'])} 条基础元组）")
            return 0
        diff = difflib.unified_diff(current.splitlines(keepends=True),
                                    rendered.splitlines(keepends=True),
                                    fromfile=GENERATED_FILE,
                                    tofile=GENERATED_FILE + ".gen")
        sys.stdout.writelines(diff)
        print("error: 角色表生成物过期（跑 just lua-roles）", file=sys.stderr)
        return 1
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(rendered, encoding="utf-8")
    print(f"[lua-roles] 已生成 {GENERATED_FILE}（{len(schema['tuples'])} 条基础元组）")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="重新生成并与已提交生成物逐字节比对")
    args = parser.parse_args(argv)
    return check_or_write(check=args.check)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
