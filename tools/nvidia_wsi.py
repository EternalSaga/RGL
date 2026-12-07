#!/usr/bin/env python3
"""在 NVIDIA 上走 vendored WSI Layer 的 headless surface 路径（stdlib-only）。

从 Justfile 的 `smoke-dgpu-wsi` / `shot-dgpu-wsi` 搬出来（2026-12-07 Justfile 治理）。
两个配方的 7 行环境准备逐字相同，这里只留一份；参数用 argv 列表交给 `tools/smoke.py`，
不经过第二层 shell。

前提：先 `just wsi-layer`。NVIDIA Linux 驱动不 advertise `VK_EXT_headless_surface`，本层
伪造 headless surface + swapchain，使 headless 的 WSI/acquire/present 路径与 AMD/Intel 一致。
"""
from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WSI_LAYER = ROOT / "build" / "wsi-layer" / "libVkLayer_window_system_integration.so"
ICD_DIRS = (Path("/usr/share/vulkan/icd.d"), Path("/etc/vulkan/icd.d"))


def find_nvidia_icd() -> Path | None:
    for directory in ICD_DIRS:
        matches = sorted(directory.glob("nvidia_icd*.json"))
        if matches:
            return matches[0]
    return None


def main(argv: list[str]) -> int:
    if not argv or argv[0] not in ("smoke", "shot"):
        print("Usage: python tools/nvidia_wsi.py {smoke|shot} [smoke.py args...]", file=sys.stderr)
        return 2
    mode, args = argv[0], argv[1:]

    icd = find_nvidia_icd()
    if icd is None:
        print("Error: nvidia ICD json not found")
        return 1
    if not WSI_LAYER.is_file():
        print("Error: WSI layer not built; run 'just wsi-layer' first")
        return 1

    env = dict(
        os.environ,
        VK_DRIVER_FILES=str(icd),
        VK_ADD_LAYER_PATH=str(WSI_LAYER.parent),
        VK_INSTANCE_LAYERS="VK_LAYER_window_system_integration",
    )
    return subprocess.call(
        [sys.executable, str(ROOT / "tools" / "smoke.py"), mode, *args],
        cwd=str(ROOT), env=env,
    )


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
