#!/usr/bin/env python3
"""启动 Knodax 引擎（stdlib-only）：统一 CWD、配置目录注入、Linux 驱动隔离与退出码透传。

从 Justfile 的 `run*` / `check-run-ready` / `run-{igpu,dgpu,intel}` 搬出来
（2026-12-07 Justfile 治理）。命名参数走 argv，不再在 Justfile 里复制四份 `python -c`。

引擎契约（不要改）：CWD 必须是 `build/kdx/`，程序按相对路径读 `configs/*.lua` 与
`generated_shaders/*.spv`。可执行文件用**绝对路径**交给 CreateProcess（Windows 不认
`./` 前缀）；子进程退出码必须原样透传，否则引擎崩了 `just run` 还报 0。

用法：
  just playground [--config-dir ...]               # 统一运行入口（just run 是它的别名）
  just playground bistro-out                       # 预设子入口（见 ENTRY_CONFIG_DIRS）
  just playground bistro-inner                     # Bistro 室内（Wine）
  just playground bistro-night                     # Bistro 室内夜景
  python tools/run_engine.py                       # 出厂配置
  python tools/run_engine.py --config-dir qa/configs/proc_scene
  python tools/run_engine.py --wx                  # wx 编辑器：无项目目录 = 项目大厅
  python tools/run_engine.py --config-dir qa/configs/mesh_cell --wx
  python tools/run_engine.py --driver radeon       # igpu
  python tools/run_engine.py --driver nvidia       # dGPU（prime offload）
  python tools/run_engine.py --driver intel
  python tools/run_engine.py --check               # 只查产物是否就绪
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_KDX = ROOT / "build" / "kdx"
EXE = BUILD_KDX / ("kdx.exe" if os.name == "nt" else "kdx")

# 预设子入口名 → 仓库相对配置目录（独立 Lua 配置目录，不依赖 shader_playground profile）。
ENTRY_CONFIG_DIRS = {
    "bistro-out": "qa/configs/bistro_out",
    "bistro-inner": "qa/configs/bistro_inner",
    "bistro-night": "qa/configs/bistro_night",
}

ICD_DIRS = (Path("/usr/share/vulkan/icd.d"), Path("/etc/vulkan/icd.d"))
DRIVERS = {
    "radeon": ("radeon_icd.*.json", "radeon ICD json not found (Linux-only recipe)"),
    "nvidia": ("nvidia_icd*.json", "nvidia ICD json not found"),
    "intel": ("intel_icd.*.json", "intel ICD json not found (Linux-only recipe)"),
}


def check_ready() -> bool:
    """二进制 + 运行期配置 + SPV 三件套缺一即报错（不代替编译退出码）。"""
    if not EXE.is_file():
        print("Error: %s not found. Run just build first." % EXE.name)
        return False
    if not (BUILD_KDX / "configs" / "log_level.json").is_file() or \
            not (BUILD_KDX / "generated_shaders").is_dir():
        print("Error: Runtime resources missing. Run just build first.")
        return False
    return True


def find_icd(pattern: str) -> Path | None:
    for directory in ICD_DIRS:
        matches = sorted(directory.glob(pattern))
        if matches:
            return matches[0]
    return None


def driver_env(driver: str) -> dict[str, str] | None:
    """返回要注入的环境变量；ICD 找不到 = None（已经打印错误）。"""
    if os.name == "nt":
        print(f"Error: --driver {driver} is Linux-only")
        return None
    pattern, missing = DRIVERS[driver]
    icd = find_icd(pattern)
    if icd is None:
        print(f"Error: {missing}")
        return None
    env = {"VK_DRIVER_FILES": str(icd)}
    if driver == "nvidia":
        # prime offload 环境变量对 Vulkan 设备枚举无过滤作用，必须同时只暴露 NV ICD。
        env.update({
            "__NV_PRIME_RENDER_OFFLOAD": "1",
            "__NV_PRIME_RENDER_OFFLOAD_PROVIDER": os.environ.get("KDX_DGPU_PROVIDER", "3"),
            "__GLX_VENDOR_LIBRARY_NAME": "zink",
            "__VK_LAYER_NV_optimus": "NVIDIA_only",
        })
    return env


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("entry", nargs="?", choices=tuple(ENTRY_CONFIG_DIRS),
                        help="预设子入口配置目录：%s" % " / ".join(ENTRY_CONFIG_DIRS))
    parser.add_argument("--check", action="store_true", help="只检查二进制/配置/SPV，不启动引擎")
    parser.add_argument("--config-dir", metavar="DIR",
                        help="覆盖 KDX_CONFIG_DIR（相对仓库根或绝对路径）")
    parser.add_argument("--wx", action="store_true", help="启动 wx CellMap 编辑器")
    parser.add_argument("--driver", choices=("radeon", "nvidia", "intel"),
                        help="只暴露一块 Linux ICD（换机用 KDX_DGPU_PROVIDER 覆盖 provider 编号）")
    args = parser.parse_args(argv)
    if args.entry and args.config_dir:
        parser.error("预设子入口与 --config-dir 只能二选一")

    if not check_ready():
        return 1

    env = dict(os.environ)
    config_dir: Path | None = None
    if args.entry:
        config_dir = ROOT / ENTRY_CONFIG_DIRS[args.entry]
    elif args.config_dir:
        config_dir = Path(args.config_dir)
        if not config_dir.is_absolute():
            config_dir = ROOT / config_dir
    if config_dir is not None:
        if not config_dir.is_dir():
            print(f"Error: config dir not found: {config_dir}")
            return 1
        env["KDX_CONFIG_DIR"] = str(config_dir)

    if args.driver:
        extra = driver_env(args.driver)
        if extra is None:
            return 1
        env.update(extra)

    if args.check:
        return 0

    engine_args = ["--wx"] if args.wx else []
    return subprocess.call([str(EXE), *engine_args], cwd=str(BUILD_KDX), env=env)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
