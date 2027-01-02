#!/usr/bin/env python3
"""`just config` 的实现体：生成 CMake 配置命令并执行（stdlib-only）。

从 Justfile 的内嵌 Python 搬出来（2026-12-07 Justfile 治理）。行为逐字保持：
位置参数 `just config [gcc|clang|msvc] [Debug|Release]` 的互换算、Windows/Linux 两套
工具链参数、vcpkg overlay 与 triplet 都不在这里重新解释。

机器相关路径的契约（债-29）：
  - `VCPKG_ROOT` 未设时 Windows 落回 `E:/program/vcpkg`，Linux 落回 PATH 上的 vcpkg；
  - `LLVM_DIR` 未设时 Windows 落回 `C:/Program Files/LLVM`，Linux 为空串；
  - ninja 优先取 vcpkg 自带的那份，找不到落回 PATH。
用法与验收（`just --evaluate` 逐字节对拍）→ `docs/机器档案/README.md` 的「跑 just 前可设的环境变量」。
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"


def fwd(path: str | Path) -> str:
    """统一正斜杠，避免反斜杠在 Windows shell 里被转义。"""
    return str(path).replace("\\", "/")


def vcpkg_root() -> str:
    """VCPKG_ROOT > Windows 默认 > PATH 上的 vcpkg 目录。"""
    configured = os.environ.get("VCPKG_ROOT")
    if configured:
        return fwd(configured)
    if os.name == "nt":
        return fwd("E:/program/vcpkg")
    found = shutil.which("vcpkg")
    return fwd(os.path.dirname(found)) if found else ""


def llvm_root() -> str:
    configured = os.environ.get("LLVM_DIR")
    if configured:
        return fwd(configured)
    return fwd("C:/Program Files/LLVM") if os.name == "nt" else ""


def ninja_exe() -> str:
    """vcpkg 自带的 ninja 随 VCPKG_ROOT 走；找不到落回 PATH 上的 ninja。"""
    root = os.environ.get("VCPKG_ROOT") or "E:/program/vcpkg"
    candidate = Path(root) / "downloads" / "tools" / "ninja" / "1.13.1-windows" / "ninja.exe"
    return fwd(candidate) if candidate.is_file() else "ninja"


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dry-run", action="store_true", help="只打印 cmake 命令，不执行")
    parser.add_argument("--build-dir", default=None,
                        help="覆盖构建目录（默认仓库根 build/；如 build-training-off 用）")
    parser.add_argument("--define", action="append", default=[], metavar="KEY=VALUE",
                        help="追加 -DKEY=VALUE（可重复；如 --define KDX_TRAINING=OFF）")
    parser.add_argument("compiler", nargs="?", default="default")
    parser.add_argument("build_type", nargs="?", default="Release")
    args = parser.parse_args(argv)
    compiler, build_type = args.compiler, args.build_type

    # 参数位置互换检测（`just config Debug` / `just config gcc` 都有人用）。
    if build_type in ("clang", "gcc", "msvc"):
        compiler, build_type = build_type, compiler
    if compiler in ("Debug", "Release", "RelWithDebInfo", "MinSizeRel"):
        build_type, compiler = compiler, "default"

    print("=== CMake Configure (%s, %s) ===" % (build_type, compiler), flush=True)

    vcpkg = vcpkg_root()
    llvm = llvm_root()
    toolchain = Path(vcpkg) / "scripts" / "buildsystems" / "vcpkg.cmake"
    if not toolchain.is_file():
        print("Error: vcpkg toolchain not found: %s (set VCPKG_ROOT or put vcpkg on PATH)" % fwd(toolchain))
        return 1

    build_dir = Path(args.build_dir).resolve() if args.build_dir else BUILD
    cmake_cmd = [
        "cmake", "-S", fwd(ROOT), "-B", fwd(build_dir),
        "-DCMAKE_TOOLCHAIN_FILE=" + fwd(toolchain),
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        "-DVCPKG_MANIFEST_MODE=ON",
        "-DVCPKG_OVERLAY_TRIPLETS=" + fwd(ROOT / "custom-triplets"),
        "-DVCPKG_OVERLAY_PORTS=" + fwd(ROOT / "third_party" / "vcpkg-ports"),
        "-DVCPKG_APPLOCAL_DEPS=ON",
        "-DX_VCPKG_APPLOCAL_DEPS_INSTALL=ON",
        "-DVCPKG_VERBOSE=ON",
    ]
    cmake_cmd += ["-D" + define for define in args.define]

    if os.name == "nt":
        if compiler == "msvc":
            cmake_cmd += ["-G", "Visual Studio 18 2026", "-A", "x64"]
        else:
            cc = fwd(Path(llvm) / "bin" / "clang.exe")
            cxx = fwd(Path(llvm) / "bin" / "clang++.exe")
            rc = fwd(Path(llvm) / "bin" / "llvm-rc.exe")
            cmake_cmd += [
                "-G", "Ninja",
                "-DCMAKE_MAKE_PROGRAM=" + ninja_exe(),
                "-DCMAKE_C_COMPILER=" + cc,
                "-DCMAKE_CXX_COMPILER=" + cxx,
                "-DCMAKE_RC_COMPILER=" + rc,
                "-DCMAKE_BUILD_TYPE=" + build_type,
                "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG",
                "-DVCPKG_TARGET_TRIPLET=x64-windows-static",
                "-DVCPKG_HOST_TRIPLET=x64-windows-static",
            ]
    else:
        compiler_map = {
            "default": ("clang", "clang++"),
            "gcc": ("gcc", "g++"),
            "clang": ("clang", "clang++"),
        }
        cc, cxx = compiler_map.get(compiler, (compiler, compiler + "++"))
        cmake_cmd += [
            "-G", "Ninja",
            "-DCMAKE_C_COMPILER=" + cc,
            "-DCMAKE_CXX_COMPILER=" + cxx,
            "-DCMAKE_BUILD_TYPE=" + build_type,
            "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG",
            "-DVCPKG_TARGET_TRIPLET=x64-linux-native",
            "-DVCPKG_HOST_TRIPLET=x64-linux-native",
        ]

    print("  cmd: %s" % " ".join(cmake_cmd), flush=True)
    if args.dry_run:
        return 0
    return subprocess.run(cmake_cmd).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
