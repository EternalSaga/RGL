#!/usr/bin/env python3
"""`just rtgi-gate-on` 的实现体：画面双基线 + GT 全链路判据（stdlib-only）。

从 Justfile 搬出来（2026-12-07 Justfile 治理）：配方体原本是 12 条同形 grep + 一段哈希
比对，现改成一张判据表。**退出码语义一条没改**：
  * 日志判据里，除逐位锚外全部硬判 FAIL；
  * 第 64 帧逐位锚按 2026-11-17 用户裁决只 WARN + 落盘（债-196；`imgqa refuse ssim`），
    WARN 不等于「不用管」——要判画面变没变走 `just regress ab --start-frame 64`。

画面基线（2026-12-23 起，定义与选机位理由 → `docs/画面基线.md`）：
  * 基线一 = playground `anchor_ext` profile（bistro 外景 GI，imgqa `kBistroCams::wetground`
    近景机位，场景档 `bistro_exterior_wetground`）——外景基本是 GI，近景比出厂大全景更容易测出差距；
  * 基线二 = playground `anchor_int` profile（bistro 室内 DI，场景档 `bistro_interior` +
    profile 的 `rtgi_di=true`）——真实自发光灯具 + 窗外天光 + ReSTIR DI，覆盖外景几乎
    没有的直接光路径（2026-12-27 起已移除全部合成点光）；
  * 基线三/四 = 纯光栅低档 `raster_ext` / `raster_int`（`di.raster` + `SSGI` + `GTAO` +
    `point_shadows=evssm`；无逐帧 RT pass，静态点光走启动期烘焙图集）；
  * 另跑 proc_scene（RT pipeline / GT 最小 harness）：显式关回 legacy 尾，验烘焙 + GT 产物。
本脚本需要真设备、起引擎（~20s），**不进 pre-push**；它本身是 `just gates` 的第五步。
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_KDX = ROOT / "build" / "kdx"
SMOKE_LOG = BUILD_KDX / "smoke_run.log"
ANCHOR_TSV = BUILD_KDX / ".regress" / "rtgi_gate_on_anchor.tsv"
GT_CELLS = BUILD_KDX / "rt_gt_cells.bin"

# 两条基线共同要证明的实时 GI 链（缺任一条 = grep 绿但像素不是那一版，硬 FAIL）。
# 烘焙判据只认**冷跑汇总行**（`rtgi: grid bake N 探针 (…)`）——缓存命中行不以这个形态出现，
# 且本脚本把 `KDX_RTGI_CACHE=0` 注进子进程环境，确保门验的是真烘焙而不是缓存载荷。
GRID_BAKE_COLD_PATTERN = r"rtgi: grid bake \d+ 探针 \("
GI_CHAIN_CHECKS = (
    (r"Device rtgi gate: .* -> enabled=true",
     "🔴 设备没启用 RT（RT 是硬前置，启动本该失败并点名缺哪条扩展/特性）"),
    (GRID_BAKE_COLD_PATTERN,
     "🔴 门开冒烟没跑真烘焙（errors=0 是假绿；只认冷跑汇总行，缓存命中不算）"),
    (r"rtgi: grid bake cache bypass",
     "🔴 门禁没强制冷跑缓存（KDX_RTGI_CACHE=0 没传进子进程 / 旁路没生效）"),
    (r"rtgi restir: init",
     "🔴 出厂 ReSTIR 生产段没进图（rtgi.realtime 被关？）"),
    (r"rtgi restir: temporal",
     "🔴 ReSTIR temporal 没跑（M 窗复用没接）"),
    (r"rtgi: denoise_shape pack",
     "🔴 去噪尾没进图（rtgi.denoise_shape 被翻回 false？）"),
    (r"rtgi: denoise_shape temporal",
     "🔴 去噪 temporal 没跑（尾的时域累积没接）"),
    (r"pipeline entry: rtao",
     "🔴 出厂 AO 通道不是 rtao（AO 恒为 RTAO，SSAO 通道已退役 = 不该有第二条路）"),
)
EXT_CHECKS = GI_CHAIN_CHECKS + (
    (r"MASK 拒绝 [1-9]",
     "🔴 M1b 阳性锚：bistro 外景有 10 个 MASK 材质却一次没拒绝（alpha-test 没生效）"),
    (r"MASK alpha 自检 0 违例",
     "🔴 M1b 阳性锚：自检没跑（或没通过）——它判「被接受的表面必须不透明」，"
     "实测抓到过 NonUniform 索引缺失（9% 射线读错纹理）"),
)
INT_CHECKS = GI_CHAIN_CHECKS + (
    (r"scene profile: bistro_interior 生效",
     "🔴 基线二没装进 bistro_interior 场景档（跑回了外景或别的档）"),
    (r"rtgi: di lights buffer",
     "🔴 基线二没建 DI 灯 buffer（rtgi.di 被关？那就不再测直接光 DI 了）"),
    (r"rtgi: di initial",
     "🔴 基线二 ReSTIR DI initial 没进图"),
    (r"rtgi: di temporal",
     "🔴 基线二 ReSTIR DI temporal 没进图"),
    (r"rtgi: di spatial",
     "🔴 基线二 ReSTIR DI spatial 没进图"),
    (r"rtgi: di final",
     "🔴 基线二 ReSTIR DI final 没进图"),
)
# 纯光栅低档基线（raster_ext / raster_int）：图里必须是 di.raster + SSGI + GTAO + EVSSM 点光
# 阴影，且不得出现 ReSTIR GI/DI 或 RTAO 的逐帧 RT pass。
RASTER_BASE_CHECKS = (
    (r"Device rtgi gate: .* -> enabled=true",
     "🔴 设备没启用 RT（RT 仍是引擎硬前置，纯光栅只省逐帧 RT 成本）"),
    (r"graph feature: di -> di\.raster",
     "🔴 纯光栅基线没走 di.raster（di_producer 覆盖没生效？）"),
    (r"graph feature: gi -> gi\.ssgi",
     "🔴 纯光栅基线没走 gi.ssgi（gi_producer 覆盖没生效？）"),
    (r"graph feature: ao -> ao\.gtao",
     "🔴 纯光栅基线没走 ao.gtao（ao_producer 覆盖没生效？）"),
    (r"graph feature: point_shadows -> point_shadows\.evssm",
     "🔴 纯光栅基线没走 point_shadows.evssm（point_shadows 覆盖没生效？）"),
    (r"pipeline entry: gtao_upsample",
     "🔴 纯光栅基线 GTAO 上采样条目没烘（ao.gtao 没真正接线）"),
    (r"ssgi: trace shader ready",
     "🔴 纯光栅基线 SSGI trace 没装配"),
    (r"di_tile_cull: shader ready",
     "🔴 纯光栅基线 di_tile_cull 没装配（di.raster 的 Tiled 剔除缺席）"),
    (r"HiZBuilder:",
     "🔴 纯光栅基线共享 Hi-Z 没装配（GTAO/SSGI/di_tile_cull 的共同前置）"),
    (r"\A(?=[\s\S]+)(?![\s\S]*rtgi restir: init)",
     "🔴 纯光栅基线不该出现 ReSTIR GI 生产段"),
    (r"\A(?=[\s\S]+)(?![\s\S]*rtgi: di initial)",
     "🔴 纯光栅基线不该出现 ReSTIR DI"),
    (r"\A(?=[\s\S]+)(?![\s\S]*pipeline entry: rtao)",
     "🔴 纯光栅基线不该出现 RTAO"),
)
RASTER_EXT_CHECKS = RASTER_BASE_CHECKS + (
    (r"playground profile: raster_ext",
     "🔴 基线三没从 playground raster_ext profile 启动"),
    (r"scene profile: bistro_exterior_wetground 生效",
     "🔴 基线三没装进 bistro_exterior_wetground 场景档"),
    (r"PointEvssmShadow:",
     "🔴 基线三 EVSSM 点光阴影没构造（point_shadows=evssm 覆盖没生效）"),
    (r"pipeline entry: point_shadow",
     "🔴 基线三 point_shadow 条目没烘"),
)
RASTER_INT_CHECKS = RASTER_BASE_CHECKS + (
    (r"playground profile: raster_int",
     "🔴 基线四没从 playground raster_int profile 启动"),
    (r"scene profile: bistro_interior 生效",
     "🔴 基线四没装进 bistro_interior 场景档"),
    (r"static_point_shadow: (baked 17 lights|cache hit \(17 lights)",
     "🔴 基线四静态点光图集没 bake/缓存命中（17 盏灯应全部覆盖，或缓存行口径变了）"),
    (r"PointEvssmShadow:",
     "🔴 基线四 EVSSM 点光阴影没构造（point_shadows=evssm 覆盖没生效）"),
    (r"pipeline entry: point_shadow",
     "🔴 基线四 point_shadow 条目没烘"),
)
PROC_CHECKS = (
    (r"Device rt_pipeline gate: .* -> enabled=true",
     "🔴 proc 冒烟没启用 RT pipeline"),
    (GRID_BAKE_COLD_PATTERN,
     "🔴 proc 冒烟没跑真烘焙（缓存命中不算）"),
    (r"MASK 拒绝 0）",
     "🔴 M1b 反向锚：proc 无 MASK 材质，拒绝次数必须是 0（判 isMask 写错/纹理索引越界）"),
)


@dataclass(frozen=True)
class Baseline:
    """一条画面基线：配方参数 + 日志判据 + 第 64 帧逐位锚（旁证）。"""
    key: str
    label: str
    image_name: str
    sets: tuple[str, ...]
    checks: tuple[tuple[str, str], ...]
    expected_anchor: str


BASELINES = (
    Baseline(
        key="baseline1_ext_gi",
        label="基线一：bistro 外景 GI（playground anchor_ext / imgqa wetground 机位）",
        image_name="baseline1_ext_gi",
        sets=('playground:profile="anchor_ext"',),
        checks=EXT_CHECKS,
        expected_anchor="344503ad5834c2e3",
    ),
    Baseline(
        key="baseline2_int_di",
        label="基线二：bistro 室内 DI（playground anchor_int profile，含 rtgi_di=true；真实灯具+天光）",
        image_name="baseline2_int_di",
        sets=('playground:profile="anchor_int"',),
        checks=INT_CHECKS,
        expected_anchor="86aa4bf0031d69fb",
    ),
    Baseline(
        key="baseline3_raster_ext",
        label="基线三：bistro 外景纯光栅（playground raster_ext profile；di.raster+SSGI+GTAO+EVSSM）",
        image_name="baseline3_raster_ext",
        sets=('playground:profile="raster_ext"',),
        checks=RASTER_EXT_CHECKS,
        expected_anchor="4595e83e3df790d4",
    ),
    Baseline(
        key="baseline4_raster_int",
        label="基线四：bistro 室内纯光栅（playground raster_int profile；di.raster+SSGI+GTAO+EVSSM）",
        image_name="baseline4_raster_int",
        sets=('playground:profile="raster_int"',),
        checks=RASTER_INT_CHECKS,
        expected_anchor="dcd901f884cf738e",
    ),
)

# 每条模式都必须有阳性样本（`--selftest` 用；改模式不补样本会当场红）。
SELFTEST_SAMPLES = {
    r"Device rtgi gate: .* -> enabled=true": "Device rtgi gate: rtgi=1 -> enabled=true",
    GRID_BAKE_COLD_PATTERN: "rtgi: grid bake 2048 探针 (8x4x8) / 射线 256→1024",
    r"rtgi: grid bake cache bypass": "rtgi: grid bake cache bypass：KDX_RTGI_CACHE=0（本次不读不写缓存）",
    r"rtgi restir: init": "rtgi restir: init",
    r"rtgi restir: temporal": "rtgi restir: temporal",
    r"rtgi: denoise_shape pack": "rtgi: denoise_shape pack",
    r"rtgi: denoise_shape temporal": "rtgi: denoise_shape temporal",
    r"pipeline entry: rtao": "pipeline entry: rtao",
    r"MASK 拒绝 [1-9]": "MASK 拒绝 3（alpha-test）",
    r"MASK alpha 自检 0 违例": "MASK alpha 自检 0 违例",
    r"scene profile: bistro_interior 生效":
        "scene profile: bistro_interior 生效（entities=1 pointLights=0 spin=false camera=yes）",
    r"rtgi: di lights buffer": "rtgi: di lights buffer 3 slots × 64B",
    r"rtgi: di initial": "rtgi: di initial full-res 1280x720",
    r"rtgi: di temporal": "rtgi: di temporal full-res 1280x720",
    r"rtgi: di spatial": "rtgi: di spatial full-res 1280x720",
    r"rtgi: di final": "rtgi: di final full-res 1280x720",
    r"graph feature: di -> di\.raster": "graph feature: di -> di.raster（graph，resolved）",
    r"graph feature: gi -> gi\.ssgi": "graph feature: gi -> gi.ssgi（graph，resolved）",
    r"graph feature: ao -> ao\.gtao": "graph feature: ao -> ao.gtao（graph，resolved）",
    r"graph feature: point_shadows -> point_shadows\.evssm":
        "graph feature: point_shadows -> point_shadows.evssm（graph，resolved）",
    r"pipeline entry: gtao_upsample": "pipeline entry: gtao_upsample（GTAO 联合双边上采样）",
    r"ssgi: trace shader ready": "ssgi: trace shader ready（scene_hdr slot 1）",
    r"di_tile_cull: shader ready": "di_tile_cull: shader ready（hi_z slot 1 / di_tile_lights slot 2）",
    r"HiZBuilder:": "HiZBuilder: 1280x720 rg32_sfloat x8 mip",
    r"\A(?=[\s\S]+)(?![\s\S]*rtgi restir: init)": "ok",
    r"\A(?=[\s\S]+)(?![\s\S]*rtgi: di initial)": "ok",
    r"\A(?=[\s\S]+)(?![\s\S]*pipeline entry: rtao)": "ok",
    r"playground profile: raster_ext":
        "playground profile: raster_ext (scene_profile=bistro_exterior_wetground, anchor=true)",
    r"playground profile: raster_int":
        "playground profile: raster_int (scene_profile=bistro_interior, anchor=true)",
    r"scene profile: bistro_exterior_wetground 生效":
        "scene profile: bistro_exterior_wetground 生效（entities=1 pointLights=0 spin=false camera=yes）",
    r"PointEvssmShadow:":
        "PointEvssmShadow: 1280x1280 D32 图集 + 1280x1280 RGBA16F x8 mip",
    r"pipeline entry: point_shadow":
        "pipeline entry: point_shadow（前向点光阴影；spec point_shadow_policy = 策略变体）",
    r"static_point_shadow: (baked 17 lights|cache hit \(17 lights)":
        "static_point_shadow: cache hit (17 lights, 256x256, 0.52 ms)",
    r"Device rt_pipeline gate: .* -> enabled=true":
        "Device rt_pipeline gate: ray tracing=1 -> enabled=true",
    r"MASK 拒绝 0）": "MASK 拒绝 0）",
}


def run_just(*args: str) -> int:
    """在当前仓库根跑一条 just 配方；输出原样透传。"""
    return subprocess.run(["just", *args], cwd=str(ROOT)).returncode


def check_log(checks: tuple[tuple[str, str], ...], label: str) -> bool:
    if not SMOKE_LOG.is_file():
        print(f"🔴 {label}：日志不在场：{SMOKE_LOG}")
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
        print("[rtgi-gate-on] ⚠ pgrep 不在 PATH，跳过残留 kdx 进程检查")
        return True
    probe = subprocess.run(["pgrep", "-cx", "kdx"], capture_output=True, text=True)
    if probe.returncode == 0:
        print("🔴 有残留 kdx 进程（先 pkill）")
        return False
    return True


def check_anchor(baseline: Baseline) -> bool:
    """第 64 帧逐位锚：命中即报；不命中只 WARN + 落盘（债-196 的用户裁决）。"""
    shot_path = BUILD_KDX / "screenshots" / f"{baseline.image_name}.png"
    if not shot_path.is_file():
        print(f"🔴 {baseline.label}：截图不在场：{shot_path}")
        return False
    actual = hashlib.sha256(shot_path.read_bytes()).hexdigest()[:16]
    if actual == baseline.expected_anchor:
        print(f"[rtgi-gate-on] {baseline.label} 逐位锚命中 {actual}…")
        return True
    ANCHOR_TSV.parent.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    with ANCHOR_TSV.open("a", encoding="utf-8") as f:
        f.write(f"{baseline.key}\t{stamp}\t{actual}\texpect={baseline.expected_anchor}\tWARN\n")
    print(f"[rtgi-gate-on] ⚠ {baseline.label} 逐位锚**不命中**：实际 {actual}…，"
          f"期望 {baseline.expected_anchor}… "
          "⟹ **只 WARN 不 FAIL**（2026-11-17 用户裁决：逐位哈希降级为旁证，"
          "判定改「SSIM ≥ 标定档」；边界原文见 `imgqa refuse ssim`，账 → 债-196）")
    print("[rtgi-gate-on]   实际哈希已记入 build/kdx/.regress/rtgi_gate_on_anchor.tsv"
          "（旁证要落盘，别只在终端滚过去）")
    print("[rtgi-gate-on]   🔴 WARN 不等于「锚不用管」：这枚锚守的是「这张基线画出来的是这一版」，"
          "上面那组 grep 只证明链跑了。要判「画面变了还是末位漂」→ 同会话双构建加 SSIM："
          "`just regress ab --start-frame 64`；确认是有意的画质改动就换代并同步 "
          "`docs/画面基线.md` 与 `tools/rtgi_gate_on.py`")
    return True


def capture_baseline(baseline: Baseline) -> bool:
    # 直接起 smoke.py 而不是经 just shot：`--set` 的 Lua 字符串值要带引号，just 的
    # `{{ ARGS }}` 会把引号再剥一层（kdx-verify 的已知坑）⟹ 这里用参数数组避开 sh。
    args = [sys.executable, str(ROOT / "tools" / "smoke.py"), "shot",
            "--name", baseline.image_name, "--start-frame", "64"]
    for item in baseline.sets:
        args += ["--set", item]
    if subprocess.run(args, cwd=str(ROOT)).returncode != 0:
        return False
    if not check_log(baseline.checks, baseline.label):
        return False
    return check_anchor(baseline)


def selftest() -> int:
    all_checks = (*GI_CHAIN_CHECKS, *EXT_CHECKS, *INT_CHECKS, *RASTER_EXT_CHECKS,
                  *RASTER_INT_CHECKS, *PROC_CHECKS)
    missing = [p for p, _ in all_checks if p not in SELFTEST_SAMPLES]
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
    for baseline in BASELINES:
        if not baseline.expected_anchor:
            print(f"🔴 selftest：基线 {baseline.key} 缺逐位锚常量")
            return 1
    # 反向样本：缓存命中行不得匹配冷跑烘焙判据（否则门会被缓存命中骗绿）。
    if re.search(GRID_BAKE_COLD_PATTERN,
                 "rtgi: grid bake cache hit key=0123456789abcdef") is not None:
        print("🔴 selftest：冷跑烘焙判据会命中缓存命中行")
        return 1
    total = len(set(p for p, _ in all_checks))
    print(f"[rtgi-gate-on] selftest：{len(BASELINES)} 条画面基线 / {total} 条判据模式 + 锚常量 OK")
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

    # W-C4：门禁必须验证**真烘焙**（冷跑日志/锚/诊断产物），不吃磁盘缓存。
    # 子进程（smoke.py / just smoke）继承本进程环境 ⟹ 这一行覆盖全部判据路径。
    os.environ["KDX_RTGI_CACHE"] = "0"
    print("[rtgi-gate-on] 强制冷跑：KDX_RTGI_CACHE=0（不读不写 RTGI 网格缓存）")

    for baseline in BASELINES:
        if not capture_baseline(baseline):
            return 1

    # proc 场景的 GT 检查必须吃本次运行的产物，先删上一次的。
    GT_CELLS.unlink(missing_ok=True)
    # proc 配置 rtgi.realtime=false ⟹ ReSTIR 生产段不在图里；去噪尾的门也显式关掉，
    # 保证这条冒烟只验烘焙 + GT 产物（与它自己 runtime.lua 的钉法一致）。
    if run_just("smoke", "--config-base", "qa/configs/proc_scene",
                "--set", "rtgi.reference=true",
                "--set", "rtgi.denoise_shape=false",
                "--set", "rtgi.denoise_split_tail=false") != 0:
        return 1
    if not check_log(PROC_CHECKS, "proc_scene GT"):
        return 1
    if not GT_CELLS.is_file() or GT_CELLS.stat().st_size == 0:
        print("🔴 GT 总传输产物不在场（rtgi.reference 没真跑）")
        return 1

    print("[rtgi-gate-on] 四画面基线 + GT 全链路全绿（外景 GI / 室内 DI / 外景纯光栅 / 室内纯光栅 / 实时烘焙）")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
