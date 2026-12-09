#!/usr/bin/env python3
"""`just rtgi-gate-on` 的实现体：门开冒烟 + GT 全链路判据（stdlib-only）。

从 Justfile 搬出来（2026-12-07 Justfile 治理）：配方体原本是 12 条同形 grep + 一段哈希
比对，现改成一张判据表。**退出码语义一条没改**：
  * 12 条日志判据里，除逐位锚外全部硬判 FAIL；
  * 第 64 帧逐位锚按 2026-11-17 用户裁决只 WARN + 落盘（债-196；`imgqa refuse ssim`），
    WARN 不等于「不用管」——要判画面变没变走 `just regress ab --start-frame 64`。

两个场景：
  * bistro 出厂（实时 RTGI + RTAO 交付路径）：冒烟 + 第 64 帧截图锚；
  * proc_scene（RT pipeline / GT 最小 harness）：显式关回 legacy 尾，验烘焙 + GT 产物。
本脚本需要真设备、起引擎（~20s），**不进 pre-push**；它本身是 `just gates` 的第五步。
"""
from __future__ import annotations

import argparse
import hashlib
import re
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_RGL = ROOT / "build" / "rgl"
SMOKE_LOG = BUILD_RGL / "smoke_run.log"
SHOT_PATH = BUILD_RGL / "screenshots" / "rtgi_gate_on.png"
ANCHOR_TSV = BUILD_RGL / ".regress" / "rtgi_gate_on_anchor.tsv"
GT_CELLS = BUILD_RGL / "rt_gt_cells.bin"
EXPECTED_ANCHOR = "649ede97e5f6d2f7"

BISTRO_CHECKS = (
    (r"Device rtgi gate: .* -> enabled=true",
     "🔴 门开冒烟没启用 RTGI（出厂 rtgi.enabled 被翻了？）"),
    (r"rtgi: grid bake",
     "🔴 门开冒烟没跑烘焙（errors=0 是假绿）"),
    (r"rtgi restir: init",
     "🔴 出厂 ReSTIR 生产段没进图（rtgi.realtime 被关？）"),
    (r"rtgi restir: temporal",
     "🔴 ReSTIR temporal 没跑（M 窗复用没接）"),
    (r"rtgi: denoise_shape pack",
     "🔴 NRD 形状尾没进图（rtgi.denoise_shape 被翻回 false？）"),
    (r"rtgi: denoise_shape temporal",
     "🔴 NRD temporal 没跑（尾的时域累积没接）"),
    (r"pipeline entry: rtao",
     "🔴 出厂 AO 通道不是 rtao（ao.mode 被翻回 ssao？那档在出厂 GI 下按设计无贡献 = AO 静默消失）"),
    (r"MASK 拒绝 [1-9]",
     "🔴 M1b 阳性锚：bistro 有 10 个 MASK 材质却一次没拒绝（alpha-test 没生效）"),
    (r"MASK alpha 自检 0 违例",
     "🔴 M1b 阳性锚：自检没跑（或没通过）——它判「被接受的表面必须不透明」，"
     "实测抓到过 NonUniform 索引缺失（9% 射线读错纹理）"),
)
PROC_CHECKS = (
    (r"Device rt_pipeline gate: .* -> enabled=true",
     "🔴 proc 冒烟没启用 RT pipeline"),
    (r"rtgi: grid bake",
     "🔴 proc 冒烟没跑烘焙"),
    (r"MASK 拒绝 0）",
     "🔴 M1b 反向锚：proc 无 MASK 材质，拒绝次数必须是 0（判 isMask 写错/纹理索引越界）"),
)
# 每条模式都必须有阳性样本（`--selftest` 用；改模式不补样本会当场红）。
SELFTEST_SAMPLES = {
    r"Device rtgi gate: .* -> enabled=true": "Device rtgi gate: rtgi=1 -> enabled=true",
    r"rtgi: grid bake": "rtgi: grid bake 2048 probes",
    r"rtgi restir: init": "rtgi restir: init",
    r"rtgi restir: temporal": "rtgi restir: temporal",
    r"rtgi: denoise_shape pack": "rtgi: denoise_shape pack",
    r"rtgi: denoise_shape temporal": "rtgi: denoise_shape temporal",
    r"pipeline entry: rtao": "pipeline entry: rtao",
    r"MASK 拒绝 [1-9]": "MASK 拒绝 3（alpha-test）",
    r"MASK alpha 自检 0 违例": "MASK alpha 自检 0 违例",
    r"Device rt_pipeline gate: .* -> enabled=true":
        "Device rt_pipeline gate: ray tracing=1 -> enabled=true",
    r"MASK 拒绝 0）": "MASK 拒绝 0）",
}


def run_just(*args: str) -> int:
    """在当前仓库根跑一条 just 配方；输出原样透传。"""
    return subprocess.run(["just", *args], cwd=str(ROOT)).returncode


def check_log(checks: tuple[tuple[str, str], ...]) -> bool:
    if not SMOKE_LOG.is_file():
        print(f"🔴 冒烟日志不在场：{SMOKE_LOG}")
        return False
    text = SMOKE_LOG.read_text(encoding="utf-8", errors="replace")
    ok = True
    for pattern, message in checks:
        if re.search(pattern, text) is None:
            print(message)
            ok = False
    return ok


def check_residual_processes() -> bool:
    if shutil.which("pgrep") is None:
        print("[rtgi-gate-on] ⚠ pgrep 不在 PATH，跳过残留 rgl 进程检查")
        return True
    probe = subprocess.run(["pgrep", "-cx", "rgl"], capture_output=True, text=True)
    if probe.returncode == 0:
        print("🔴 有残留 rgl 进程（先 pkill）")
        return False
    return True


def check_anchor() -> None:
    """第 64 帧逐位锚：命中即报；不命中只 WARN + 落盘（债-196 的用户裁决）。"""
    if not SHOT_PATH.is_file():
        print(f"🔴 截图不在场：{SHOT_PATH}")
        raise SystemExit(1)
    actual = hashlib.sha256(SHOT_PATH.read_bytes()).hexdigest()[:16]
    if actual == EXPECTED_ANCHOR:
        print(f"[rtgi-gate-on] 门开逐位锚命中 {actual}…"
              "（出厂实时 RTGI + RTAO 在第 64 帧的落点）")
        return
    ANCHOR_TSV.parent.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    with ANCHOR_TSV.open("a", encoding="utf-8") as f:
        f.write(f"{stamp}\t{actual}\texpect={EXPECTED_ANCHOR}\tWARN\n")
    print(f"[rtgi-gate-on] ⚠ 门开逐位锚**不命中**：实际 {actual}…，期望 {EXPECTED_ANCHOR}… "
          "⟹ **只 WARN 不 FAIL**（2026-11-17 用户裁决：逐位哈希降级为旁证，"
          "判定改「SSIM ≥ 标定档」；边界原文见 `imgqa refuse ssim`，账 → 债-196）")
    print("[rtgi-gate-on]   实际哈希已记入 build/rgl/.regress/rtgi_gate_on_anchor.tsv"
          "（旁证要落盘，别只在终端滚过去）")
    print("[rtgi-gate-on]   🔴 WARN 不等于「锚不用管」：这枚锚守的是「门开路径画出来的是这一版」，"
          "上面那组 grep 只证明链跑了。要判「画面变了还是末位漂」→ 同会话双构建加 SSIM："
          "`just regress ab --start-frame 64`；确认是有意的画质改动就连同三枚门关锚一起换代，"
          "并同步 还债总账 的红线块")


def selftest() -> int:
    missing = [p for p, _ in (*BISTRO_CHECKS, *PROC_CHECKS) if p not in SELFTEST_SAMPLES]
    if missing:
        print("🔴 selftest：以下判据模式没有阳性样本：" + ", ".join(missing))
        return 1
    for pattern in SELFTEST_SAMPLES:
        if re.search(pattern, "") is not None:
            print(f"🔴 selftest：模式对空日志也命中（判据失效）：{pattern}")
            return 1
        if re.search(pattern, SELFTEST_SAMPLES[pattern]) is None:
            print(f"🔴 selftest：阳性样本不命中：{pattern}")
            return 1
    total = len(BISTRO_CHECKS) + len(PROC_CHECKS)
    print(f"[rtgi-gate-on] selftest：{total} 条判据模式 + 锚常量 OK")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true",
                        help="只验证判据模式有阳性样本、不启动引擎")
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()

    if not check_residual_processes():
        return 1

    if run_just("smoke") != 0:
        return 1
    if not check_log(BISTRO_CHECKS):
        return 1

    if run_just("shot", "--name", "rtgi_gate_on", "--start-frame", "64") != 0:
        return 1
    check_anchor()

    # proc 场景的 GT 检查必须吃本次运行的产物，先删上一次的。
    GT_CELLS.unlink(missing_ok=True)
    # proc 配置 rtgi.realtime=false ⟹ ReSTIR 生产段不在图里；去噪尾的门也显式关掉，
    # 保证这条冒烟只验烘焙 + GT 产物（与它自己 runtime.lua 的钉法一致）。
    if run_just("smoke", "--config-base", "qa/configs/proc_scene",
                "--set", "rtgi.enabled=true", "--set", "rtgi.reference=true",
                "--set", "rtgi.denoise_shape=false",
                "--set", "rtgi.denoise_split_tail=false") != 0:
        return 1
    if not check_log(PROC_CHECKS):
        return 1
    if not GT_CELLS.is_file() or GT_CELLS.stat().st_size == 0:
        print("🔴 GT 总传输产物不在场（rtgi.reference 没真跑）")
        return 1

    print("[rtgi-gate-on] 门开两场景全绿（实时烘焙 + GT 全链路）")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
