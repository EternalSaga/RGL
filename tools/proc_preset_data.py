#!/usr/bin/env python3
"""RTGI 批 2 刀 4b-0：独立解析**预设数据档**（`rgl/data/presets/procedural_presets.lua`）。

存在理由（→ `git:docs/rtgi批2_场景TLAS.md` §1.9.2 第 5 条）：本刀把预设的几何参数与外观从
C++ constexpr 搬进一份 lua 数据档，代价是**必须证明这份档可被独立解析**——否则"两侧消费
同一份数据"只是引擎一侧的自说自话。刀 4b-1 的闭式追交器将吃这份档，而它**不许 import 引擎**
（`tools/imgqa/CMakeLists.txt` 明写"别照本行推广"，理由：闭式解的价值是"独立第二实现"）。

🔴 本文件**只做解析与对照**，不做任何闭式判定（那是刀 4b-1）。它也不 import 引擎、
不读引擎的任何产物，只读那份 lua 档 + （`--compare-engine` 时）一段引擎日志文本。

用法：
    python3 tools/proc_preset_data.py                     # 打印四枚预设参数（与引擎日志同格式）
    python3 tools/proc_preset_data.py --compare-engine < 引擎日志里的 proc_preset: 行
    python3 tools/proc_preset_data.py --data rgl/data/presets/procedural_presets.lua

口径：数值按 **6 位有效数字**打印（与引擎 `proc_preset:` 那几行的 `{:.6g}` 同格式），
比对时按**数值**比（不是按字节），因为两侧格式化器（libstdc++/fmt 与 CPython）在极端值上
不保证逐字节一致——而"逐字节"在这里也不是要判的东西，要判的是**同一个数有没有被两侧读成
同一个数**。

依赖：Python 标准库，无第三方（项目纪律：留在 Python 的工具只准 stdlib-only）。
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

DEFAULT_DATA = Path(__file__).resolve().parent.parent / "rgl" / "data" / "procedural_presets.lua"

# 盒与墙共用的键名集合按 shape 区分；这里只**原样搬运**，不做值域校验（校验是引擎的判据，
# 工具侧再写一遍 = 第二份会漂的判据）。
_ARRAY_KEYS = ("baseColor",)


class LuaDataError(RuntimeError):
    """数据档语法/结构不符（消息带行号，与引擎侧的"启动即炸"口径对齐）。"""


# ── 极简 lua 数据解析（只覆盖这份档用到的语法：表 / 数字 / 字符串 / 布尔 / 注释）──────────


class _Scanner:
    def __init__(self, text: str) -> None:
        self.text = text
        self.pos = 0

    def fail(self, message: str) -> "LuaDataError":
        line = self.text.count("\n", 0, self.pos) + 1
        return LuaDataError(f"{message}（第 {line} 行）")

    def skip_trivia(self) -> None:
        while self.pos < len(self.text):
            ch = self.text[self.pos]
            if ch.isspace():
                self.pos += 1
                continue
            if self.text.startswith("--", self.pos):
                if self.text.startswith("--[[", self.pos):
                    end = self.text.find("]]", self.pos)
                    if end < 0:
                        raise self.fail("未闭合的 --[[ 注释")
                    self.pos = end + 2
                    continue
                nl = self.text.find("\n", self.pos)
                self.pos = len(self.text) if nl < 0 else nl + 1
                continue
            return

    def peek(self) -> str:
        self.skip_trivia()
        return self.text[self.pos] if self.pos < len(self.text) else ""

    def accept(self, literal: str) -> bool:
        self.skip_trivia()
        if self.text.startswith(literal, self.pos):
            self.pos += len(literal)
            return True
        return False

    def expect(self, literal: str) -> None:
        if not self.accept(literal):
            raise self.fail(f"期望 {literal!r}，实得 {self.text[self.pos:self.pos + 12]!r}")

    def read_name(self) -> str:
        self.skip_trivia()
        match = re.match(r"[A-Za-z_][A-Za-z0-9_]*", self.text[self.pos:])
        if not match:
            raise self.fail("期望标识符")
        self.pos += match.end()
        return match.group(0)

    def read_string(self) -> str:
        quote = self.text[self.pos]
        self.pos += 1
        start = self.pos
        while self.pos < len(self.text) and self.text[self.pos] != quote:
            if self.text[self.pos] == "\\":
                self.pos += 1
            self.pos += 1
        if self.pos >= len(self.text):
            raise self.fail("未闭合的字符串")
        value = self.text[start:self.pos]
        self.pos += 1
        return value.replace('\\"', '"').replace("\\'", "'")

    def read_number(self) -> float:
        self.skip_trivia()
        match = re.match(r"[+-]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?", self.text[self.pos:])
        if not match:
            raise self.fail("期望数字")
        self.pos += match.end()
        return float(match.group(0))


def _read_value(scan: _Scanner) -> object:
    ch = scan.peek()
    if ch == "{":
        return _read_table(scan)
    if ch in ('"', "'"):
        return scan.read_string()
    if scan.accept("true"):
        return True
    if scan.accept("false"):
        return False
    if ch == "" :
        raise scan.fail("数据档意外结束")
    return scan.read_number()


def _read_table(scan: _Scanner) -> object:
    """返回 dict（具名键）或 list（纯位置键）——与 lua 的"同一张表两种用法"同形。"""
    scan.expect("{")
    named: dict[str, object] = {}
    positional: list[object] = []
    while True:
        ch = scan.peek()
        if ch == "}":
            scan.expect("}")
            break
        if ch == "":
            raise scan.fail("未闭合的表")
        # `key = value` / `["key"] = value` 与 `value,` 两种条目形态
        key = None
        saved = scan.pos
        if ch in ('"', "'"):
            candidate = scan.read_string()
            scan.skip_trivia()
            if scan.accept("="):
                key = candidate
            else:
                scan.pos = saved
        elif re.match(r"[A-Za-z_][A-Za-z0-9_]*\s*=", scan.text[scan.pos:]):
            key = scan.read_name()
            scan.expect("=")
        value = _read_value(scan)
        if key is None:
            positional.append(value)
        else:
            named[key] = value
        if not scan.accept(","):
            scan.skip_trivia()
            if scan.accept("}"):
                break
            raise scan.fail("条目后缺 ',' 或 '}'")
    if named and positional:
        raise scan.fail("同一张表里混用了具名键与位置键（数据档不允许）")
    return named if named else positional


def parse_data(text: str) -> dict:
    """解析数据档全文，返回 `{"presets": [ {...}, ... ]}`。"""
    scan = _Scanner(text)
    scan.skip_trivia()
    if not scan.accept("return"):
        raise scan.fail("数据档须以 `return` 一张表开头")
    root = _read_value(scan)
    scan.skip_trivia()
    scan.accept(";")
    scan.skip_trivia()
    if scan.pos != len(scan.text):
        raise scan.fail("return 之后还有内容")
    if not isinstance(root, dict) or "presets" not in root:
        raise scan.fail("根表缺 presets 段")
    return root


# ── 规范化输出（与引擎 `proc_preset:` 行同格式）──────────────────────────────────────


def _g(value: object) -> str:
    return f"{float(value):.6g}"


def _geometry_fields(preset: dict) -> list[tuple[str, str]]:
    """按 shape 给出几何字段（与引擎日志的字段顺序逐字一致）。"""
    geometry = preset.get("geometry", {}) or {}
    shape = preset.get("shape", "")
    if shape == "box":
        return [("halfExtent", _g(geometry["halfExtent"])), ("halfWidth", _g(0.0)),
                ("halfHeight", _g(0.0)), ("halfThickness", _g(0.0))]
    if shape == "box3":
        return [("halfExtent", _g(0.0)), ("halfWidth", _g(geometry["halfWidth"])),
                ("halfHeight", _g(geometry["halfHeight"])),
                ("halfThickness", _g(geometry["halfThickness"]))]
    if shape == "uv_sphere":
        return [("radius", _g(geometry["radius"])), ("stacks", str(int(geometry["stacks"]))),
                ("slices", str(int(geometry["slices"])))]
    raise LuaDataError(f"未知 shape {shape!r}")


def canonical_lines(root: dict) -> list[str]:
    """每枚预设一行 `k=v ...`（键序与引擎日志一致；地面继承的半轴在这里**显式写出**）。"""
    donor = next((p for p in root["presets"] if p.get("shape") == "box" and p.get("geometry")), None)
    lines: list[str] = []
    for preset in root["presets"]:
        look = preset.get("appearance", {})
        color = ",".join(_g(c) for c in look["baseColor"])
        fields: list[tuple[str, str]] = [("type", str(preset["type"])), ("key", str(preset["key"])),
                                         ("shape", str(preset["shape"]))]
        fields += _geometry_fields(preset) if preset.get("geometry") or preset.get("shape") != "box" \
            else [("halfExtent", _g(donor["geometry"]["halfExtent"])), ("halfWidth", _g(0.0)),
                  ("halfHeight", _g(0.0)), ("halfThickness", _g(0.0))]
        fields += [("baseColor", color), ("metallic", _g(look["metallic"])),
                   ("roughness", _g(look["roughness"]))]
        lines.append(" ".join(f"{k}={v}" for k, v in fields))
    return lines


# ── 与引擎日志对照 ──────────────────────────────────────────────────────────────

_ENGINE_PREFIX = "proc_preset: type="


def _parse_kv(text: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for match in re.finditer(r"(\w+)=(\S+)", text):
        out[match.group(1)] = match.group(2)
    return out


def _numeric_fields(keys: dict[str, str]) -> dict[str, float]:
    """数值字段展平（baseColor 是逗号串的四个分量，拆开逐个比，别整串当字符串比）。"""
    out: dict[str, float] = {}
    for k, v in keys.items():
        if k in ("type", "key", "shape"):
            continue
        if k == "baseColor":
            parts = v.split(",")
            if len(parts) != 4:
                raise LuaDataError(f"baseColor 应为 4 个分量，实得 {v!r}")
            for index, part in enumerate(parts):
                out[f"baseColor[{index}]"] = float(part)
            continue
        out[k] = float(v)
    return out


def compare_engine(root: dict, engine_text: str) -> int:
    """把工具侧解析结果与引擎日志里的 `proc_preset:` 行逐字段对数值。返回进程退出码。"""
    engine_lines = [line.split("proc_preset: ", 1)[1].strip()
                    for line in engine_text.splitlines() if _ENGINE_PREFIX in line]
    mine = canonical_lines(root)
    if not engine_lines:
        print("引擎日志里没有任何 `proc_preset:` 行（引擎没跑？日志路径错？门没开？）", file=sys.stderr)
        return 2
    if len(engine_lines) != len(mine):
        print(f"枚数不符：工具侧 {len(mine)} 枚，引擎日志 {len(engine_lines)} 行", file=sys.stderr)
        return 2
    failures = 0
    for index, (mine_line, engine_line) in enumerate(zip(mine, engine_lines)):
        a, b = _parse_kv(mine_line), _parse_kv(engine_line)
        if (a.get("type"), a.get("key"), a.get("shape")) != (b.get("type"), b.get("key"), b.get("shape")):
            print(f"[{index}] 身份不符：工具 {a.get('type')}/{a.get('key')}/{a.get('shape')} "
				  f"vs 引擎 {b.get('type')}/{b.get('key')}/{b.get('shape')}", file=sys.stderr)
            failures += 1
            continue
        na, nb = _numeric_fields(a), _numeric_fields(b)
        if na.keys() != nb.keys():
            print(f"[{index}] {a['type']} 字段集合不符：{sorted(na)} vs {sorted(nb)}", file=sys.stderr)
            failures += 1
            continue
        for key in sorted(na):
            if na[key] != nb[key]:
                print(f"[{index}] {a['type']}.{key} 数值不符：工具 {na[key]!r} vs 引擎 {nb[key]!r}",
                      file=sys.stderr)
                failures += 1
    if failures:
        print(f"对照失败 {failures} 处", file=sys.stderr)
        return 1
    print(f"对照通过：{len(mine)} 枚预设的每个数值字段，工具侧独立解析 == 引擎加载行")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--data", type=Path, default=DEFAULT_DATA, help="数据档路径")
    parser.add_argument("--compare-engine", action="store_true",
                        help="从 stdin 读引擎日志（或其中的 proc_preset: 行），逐字段对数值")
    args = parser.parse_args(argv)

    root = parse_data(args.data.read_text(encoding="utf-8"))
    if args.compare_engine:
        return compare_engine(root, sys.stdin.read())
    print(f"# {args.data}")
    for line in canonical_lines(root):
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
