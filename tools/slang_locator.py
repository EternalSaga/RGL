#!/usr/bin/env python3
"""Slang 工具链定位（stdlib-only）：与 cmake/SlangFetch.cmake 同一优先级。

优先级（与 CMake 一致）：
  1. $ENV{SLANGC_DIR}/slangc（显式覆盖）
  2. 上次 configure 写下的 build/slang_build_info.txt（权威：反映该 build 实际用的编译器）
  3. 系统 PATH 的 slangc（KDX_SLANG_SYSTEM 默认 ON；OFF 时跳过）
  4. build/_deps/slang-prebuilt-src/bin/slangc（FetchContent 回退 pin）

只服务 dev-only 脚本（upscale_grad_check / bug 探针）；生产构建只认 CMake 变量。
"""
from __future__ import annotations

import os
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INFO_NAME = "slang_build_info.txt"


def read_build_info(root: Path | None = None) -> dict[str, str]:
    base = Path(root) if root else ROOT
    path = base / "build" / INFO_NAME
    info: dict[str, str] = {}
    if not path.is_file():
        return info
    for line in path.read_text(encoding="utf-8").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            info[key.strip()] = value.strip()
    return info


def system_slang_enabled() -> bool:
    raw = os.environ.get("KDX_SLANG_SYSTEM")
    if raw is None:
        return True
    return raw.strip().upper() not in ("OFF", "0", "FALSE", "NO")


def find_slangc(root: Path | None = None) -> Path:
    base = Path(root) if root else ROOT
    env_dir = os.environ.get("SLANGC_DIR")
    if env_dir:
        q = Path(env_dir) / "slangc"
        if q.is_file():
            return q.resolve()
        raise FileNotFoundError(
            f"SLANGC_DIR={env_dir!r} 下找不到 slangc（显式覆盖无效）")

    info = read_build_info(base)
    sys_on = system_slang_enabled()
    if info.get("slangc"):
        stale_system_choice = (
            not sys_on
            and info.get("system_enabled", "ON").strip().upper() not in ("OFF", "0", "FALSE", "NO")
            and info.get("source", "") == "系统 PATH"
        )
        p = Path(info["slangc"])
        if p.is_file() and not stale_system_choice:
            return p.resolve()

    if sys_on:
        found = shutil.which("slangc")
        if found:
            return Path(found).resolve()

    prebuilt = base / "build" / "_deps" / "slang-prebuilt-src" / "bin" / "slangc"
    if prebuilt.is_file():
        return prebuilt.resolve()

    if not sys_on:
        raise FileNotFoundError(
            "KDX_SLANG_SYSTEM=OFF 但找不到 FetchContent 预构建 slangc"
            f"（期望 {prebuilt}；先 just config）")
    raise FileNotFoundError(
        f"找不到 slangc（系统 PATH / SLANGC_DIR / {prebuilt}；先 just config）")


def find_prelude_header(slangc: Path, root: Path | None = None) -> Path | None:
    base = Path(root) if root else ROOT
    info = read_build_info(base)
    cands: list[Path] = []
    prelude_dir = info.get("prelude_include", "")
    if prelude_dir:
        cands.append(Path(prelude_dir) / "slang-cpp-prelude.h")
    exe = Path(slangc).resolve()
    prefix = exe.parent.parent
    cands += [
        prefix / "include" / "slang-cpp-prelude.h",
        prefix / "include" / "shader-slang" / "slang-cpp-prelude.h",
        Path("/usr/include/shader-slang/slang-cpp-prelude.h"),
        Path("/usr/local/include/shader-slang/slang-cpp-prelude.h"),
        base / "build" / "_deps" / "slang-prebuilt-src" / "include" / "slang-cpp-prelude.h",
    ]
    for cand in cands:
        if cand.is_file():
            return cand.resolve()
    return None
