#!/usr/bin/env python3
"""Lua FFI stub 的生成 / 逐字节对账（stdlib-only）。

从 Justfile 的 `lua-stub` / `lua-stub-check` 两个配方搬出来（2026-12-07 Justfile 治理）。
每份 FFI 面写成 `ENTRIES` 的一行：加一份新面只改那张表（+ 对应的 producer target），
不在配方里各抄一遍生成/对账步骤。

两个来源、职责不重叠（lua_cpp 的 apigen 设计）：
  * 语义（脚本名/arity/返回值/可失败/所有权/has_context）= 运行时契约清单
    （`build/tools/ffi_contract_dump --dump-contract`；注册表是唯一真相源）；
  * 参数名 = C++ AST（`tools/*_script_api.hpp`；函数指针类型里没有名字）。
生成物 `tools/lua/*_demo_api.lua` 是 `---@meta` stub（编辑器补全 / 人读；引擎不加载它）。

用法：
  python tools/lua_stub.py          重新生成（改了 FFI 注册点或 api 头之后）
  python tools/lua_stub.py --check  重新生成到 build/ 并逐字节比对（进 tools-check = 进 gates）
"""
from __future__ import annotations

import argparse
import difflib
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"

# (api 头, 已提交的 stub, 运行时契约 producer, 对账时生成到 build/ 的文件名)
ENTRIES = (
    ("tools/physics_script_api.hpp", "tools/lua/physics_demo_api.lua",
     "tools/ffi_contract_dump", "physics_demo_api.gen.lua"),
    ("tools/play_script_api.hpp", "tools/lua/play_demo_api.lua",
     "tools/play_ffi_contract_dump", "play_demo_api.gen.lua"),
    ("tools/entity_script_api.hpp", "tools/lua/entity_script_api.lua",
     "tools/entity_ffi_contract_dump", "entity_script_api.gen.lua"),
)
TARGETS = ("ffi_contract_dump", "play_ffi_contract_dump", "entity_ffi_contract_dump", "sig_dump")
APIGEN = "third_party/lua_cpp/tools/ffi/apigen.py"


def build_targets() -> int:
    rc = subprocess.run(
        ["cmake", "--build", str(BUILD), "--target", *TARGETS,
         "--parallel", str(os.cpu_count() or 4)],
        cwd=str(ROOT),
    ).returncode
    if rc != 0:
        return rc
    src = BUILD / "third_party" / "lua_cpp" / "sig_dump"
    dst = BUILD / "sig_dump"
    if not src.is_file():
        print(f"Error: {src} not found after building {TARGETS}", file=sys.stderr)
        return 1
    shutil.copy(src, dst)  # copy（不是 copyfile）：保留可执行位，dst 新建时不带它
    return 0


ROLE_HEADER = "--!role meta stub\n"


def _ensure_role_header(path: Path) -> None:
    text = path.read_text(encoding="utf-8")
    if text.startswith(ROLE_HEADER):
        return
    path.write_text(ROLE_HEADER + text, encoding="utf-8")


def run_apigen(header: str, stub: str, producer: str, out: str) -> int:
    env = dict(os.environ, LUACPP_BUILD=str(BUILD))
    rc = subprocess.run(
        [sys.executable, APIGEN, "stub",
         "--header", header, "--stub", stub, "--producer", producer, "--out", out,
         "--strict-strings"],
        cwd=str(ROOT), env=env,
    ).returncode
    if rc == 0:
        _ensure_role_header(Path(out) if Path(out).is_absolute() else ROOT / out)
    return rc


def check_one(header: str, stub: str, producer: str, generated: str) -> bool:
    expected = ROOT / stub
    actual = BUILD / generated
    if not actual.is_file():
        print(f"🔴 生成物缺失：{actual}", file=sys.stderr)
        return False
    expected_text = expected.read_text(encoding="utf-8")
    actual_text = actual.read_text(encoding="utf-8")
    if expected_text == actual_text:
        return True
    diff = difflib.unified_diff(
        expected_text.splitlines(keepends=True),
        actual_text.splitlines(keepends=True),
        fromfile=str(stub), tofile=str(actual.relative_to(ROOT)),
    )
    sys.stdout.writelines(diff)
    return False


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="生成到 build/ 并与已提交的 stub 逐字节比对")
    args = parser.parse_args(argv)

    rc = build_targets()
    if rc != 0:
        return rc

    if args.check:
        for header, stub, producer, generated in ENTRIES:
            if run_apigen(header, stub, producer, f"build/{generated}") != 0:
                return 1
            if not check_one(header, stub, producer, generated):
                # 文件名的前缀就是面名（physics_demo / play_demo / entity_script）
                label = generated.split("_api.gen.lua")[0]
                print(f"🔴 {label} Lua stub 与运行时契约/AST 不一致"
                      "（跑 just lua-stub 重新生成）", file=sys.stderr)
                return 1
        print("[lua-stub] 三份生成物（physics_demo / play_demo / entity_script）"
              "与运行时契约清单 + C++ AST 一致")
        return 0

    for header, stub, producer, _generated in ENTRIES:
        if run_apigen(header, stub, producer, stub) != 0:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
