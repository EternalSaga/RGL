#!/usr/bin/env python3
"""配置热重载扫描驱动（stdlib-only）：**单进程**换配置连拍。

## 为什么要有这个模块

本机实测（2026-10-29）：引擎**启动 12.1s**、同一进程内**每多一拍 0.29s**、改配置到热重载
生效 **0.05s**。⟹ 任何"逐样本重开一次进程"的扫描表（`regress.capture` 那种形态），成本
几乎全是**重复初始化 Vulkan**，而不是渲染。同一张 38 档 × 2 拍的表：

| 跑法 | 墙钟 |
|---|---|
| 进程-per-样本（`regress.capture`） | **8.1 分钟** |
| 本模块（一次启动 + 热重载 + `/shot`） | **≈35 秒** |

所以把快路径做成**默认路径**：新写的扫描表 import 本模块就不会再掉进那个坑，而且本模块
**当场把每拍成本量出来**（判据 ③），有人把重开进程塞回扫描里会直接红，而不是让人等到怀疑
人生。

## 三条硬判据（写死在类里，**不做成 flag**——能调 = 能调绿）

① **门必须真的开成 `config_reload = true`**。它是出厂默认关的调试门；没开的话"改文件"永远
    不出声，而失效形态是**每一档都拍到同一张参考图**（整张表安静地全是 0，看起来像"这个量
    真的不敏感"）。所以开完立刻回读 staging 的 lua 核对，不留到判据阶段。
② **每档必须等到热重载回显**，且调用方的 `confirm` 必须认这一档。等不到 = 这个键**没接进
    热重载白名单**（`rgl/main_wiring.cppm` 的 scene.lua 回调），当场点名，不含糊。
③ **每拍边际成本 < `SHOT_COST_LIMIT_S`**。超了说明这一"拍"里混进了进程级开销（重开引擎 /
    卡在某帧），此时表上的时间预算与结论都不可信。
④ **每档必须拿到逐位相同的两拍**才出读数（拿不到就重拍，上限 `rounds_limit` 轮）。本机
    实测同档连拍会**偶发**瞬态漂移（56 档里 2 档），所以"两拍不同"既不能读成结构性失败
    （量具会永远跑不完），也不能读成通过（假绿）——重拍 + **把瞬态记进账**（`Arm.rounds`
    / `Arm.transients`），瞬态占比的上限由调用方按自己的表设（见 `transient_report`）。

## 配置只写 staging

`RGL_CONFIG_DIR` 指向的目录**同时就是** `HotReloader` 的监视目录（见 `main_wiring.cppm`
的 `wireHotReload`），所以本模块写的是 `smoke.STAGING` 里的副本 ——
**不碰受版本控制的 `configs/`**，跑完也不需要"把副本复原"这一步（那一步以前会漏）。

## 前置

`just build` 已跑过；单实例（`smoke.single_instance_or_die`）；**不开可见窗**（headless +
llm_debug 关，截图走 RPC `/shot`）。

用法（最小）：

    import cfgscan
    with cfgscan.Scanner() as scan:
        ref = scan.arm("ref", None, None, runs=2)[0]        # 恒等参考档（不写配置）
        for g in (1.02, 1.05):
            shots = scan.arm("l1", "environment.sh_band_gain", f"{{1,{g},1}}", runs=2,
                             confirm=my_confirm)
"""

from __future__ import annotations

import contextlib
import dataclasses
import os
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import regress  # noqa: E402  采集层（staging / RPC / 端口 / 预热）
import smoke  # noqa: E402   staging 目录与 lua 打键

ROOT = regress.ROOT

# 热重载生效的**唯一**可观测面（main_wiring 的 info 行）。等不到它 = 键没接进白名单。
RELOAD_LINE = "hot_reload: scene.lua 已套用"

# 热重载之后、第一拍之前要等的稳定时间（秒）。为什么不是 0：重载在**帧边界**回调，而 /shot
# 是"本帧收单、本帧回读"——回调若晚于本帧填 scene data，这一拍拍到的还是旧档。
# 0.35s ≈ 一帧（实测每拍 0.29s）。拍早了不会被读成"新档"：两拍不等 → 调用方的逐位一致判据红。
SETTLE_S = 0.35

# 判据 ③ 的尺：单拍（RPC /shot + 写盘）实测 0.29s，给 5 倍余量。
SHOT_COST_LIMIT_S = 1.5

# 等热重载回显的上限（秒）。实测 0.05s；给 30s 是因为慢机器上帧边界本身可能几秒才过一次。
RELOAD_TIMEOUT_S = 30.0


class ScanError(RuntimeError):
    """扫描通道的结构性失败（门没开 / 键没接 / 太慢 / 引擎没出图）。"""


@dataclasses.dataclass
class Sample:
    """一档里的一拍。"""

    png: Path
    sha: str
    cost_s: float = 0.0          # 这一拍的墙钟（判据 ③ 的输入）


@dataclasses.dataclass
class Arm:
    """一个档的采集结果：**可复现的那一张** + 瞬态漂移的账。

    🔴 为什么不是"两拍相同就行，不同就红"：本机实测同一进程、同一配置连拍 8 张会**偶发**
    逐位不同（2026-10-29 全表 56 档里 2 档漂：1 像素/3 LSB 与 4 像素/138 LSB；随后同档
    连拍 8 张 0 漂）。这是**采集通道的瞬态**，不是档与档之间的差异，把它读成结构性失败会让
    量具在本机永远跑不完；把它读成"通过"又是假绿。所以：**重拍拿到可复现的一对当读数，
    同时把瞬态记进账**（`rounds` / `transients`），并由调用方对"瞬态占比"设上限。
    """

    tag: str
    sha: str                     # 出现 ≥2 次的那个哈希（= 本档读数的出处）
    png: Path                    # 对应的那张图
    shots: list = dataclasses.field(default_factory=list)
    rounds: int = 1              # 用了几轮才拿到可复现的一对（>1 = 本档撞到瞬态）
    transients: list = dataclasses.field(default_factory=list)  # [(拍号, 差异读数)]
    tail: str = ""               # 本档新增的日志尾部（调用方读它做 confirm / 计数）

    def img(self):
        return regress.png_decode_file(self.png)


class Scanner:
    """一次启动扫完所有档：改 staging 的配置 → 等热重载回显 → `POST /shot`。

    键一律写进 `smoke.STAGING`（= `RGL_CONFIG_DIR` = 热重载监视目录）。
    `arm(..., key=None)` = 不写配置直接拍（参考档）。
    """

    def __init__(self, cfg: "regress.Cfg | None" = None, quiet: bool = False,
                 out_dir: Path | None = None) -> None:
        self.cfg = cfg if cfg is not None else regress.Cfg()
        self.quiet = quiet
        self.out = out_dir or (regress.BUILD_RGL / ".cfgscan")
        self.log = self.out / "scan.log"
        self.proc: subprocess.Popen | None = None
        self.logf = None
        self.port = 0
        self.shot_n = 0
        self.scene = smoke.STAGING / "scene.lua"
        self.reload_waits: list[float] = []

    # ── 生命周期 ────────────────────────────────────────────────────────────
    def __enter__(self) -> "Scanner":
        smoke.single_instance_or_die()
        self.out.mkdir(parents=True, exist_ok=True)
        self.port = regress._free_port()
        regress.stage(self.cfg, f"{self.out.name}/scan_unused.png")
        smoke.patch_lua(smoke.STAGING / "runtime.lua", "llm_debug", "false")
        for key, val in (("rpc", "true"), ("rpc_port", str(self.port)),
                         ("config_reload", "true")):
            smoke.patch_lua(smoke.STAGING / "diagnostics.lua", key, val)
        self._gate_checks()
        self.logf = open(self.log, "wb")
        self.proc = subprocess.Popen([f"./{smoke.EXE_NAME}"], cwd=regress.BUILD_RGL,
                                     env=dict(os.environ, RGL_CONFIG_DIR=str(smoke.STAGING)),
                                     stdout=self.logf, stderr=subprocess.STDOUT)
        try:
            regress._wait_rpc(self.port, self.proc, 120)
            frame = regress._wait_frame(self.port, regress._default_warmup(self.cfg.aa),
                                        self.proc, 120)
        except Exception as exc:  # 起不来就别往下拍：每拍都会失败，错误信息还更差
            self._stop()
            raise ScanError(f"引擎没起到可截图的状态：{exc}（日志 {self.log}）") from exc
        if not self.quiet:
            print(f"[cfgscan] 单进程扫描：frame={frame} · RPC 127.0.0.1:{self.port} · "
                  f"监视目录 {smoke.STAGING}")
        return self

    def __exit__(self, *exc):
        self._stop()
        return False

    def _stop(self) -> None:
        if self.proc is None:
            return
        with contextlib.suppress(Exception):
            regress._rpc(self.port, "/quit", {}, timeout=10)
        try:
            self.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            raise ScanError(f"POST /quit 后引擎没退出——日志 {self.log}"
                            "（先 pgrep -cx rgl 清残留再重跑）")
        self.logf.close()
        self.proc = None

    def _gate_checks(self) -> None:
        """判据 ①：三道门**开完了回读核对**，不假设 patch 成功。

        为什么必须回读而不是信 `patch_lua`：它只保证"键命中恰好一次"，不保证命中的是
        **赢的那一次**（lua 表后写的键覆盖先写的）。config_reload 没开成的失效形态最坏——
        改文件永不出声，于是每一档都拍到同一张参考图，整张表安静地全是 0。
        """
        diag = (smoke.STAGING / "diagnostics.lua").read_text(encoding="utf-8")
        for key in ("config_reload", "rpc"):
            if not re.search(rf"^[ \t]*{key}[ \t]*=[ \t]*true[ \t]*,[ \t]*(--.*)?$",
                             diag, re.M):
                raise ScanError(f"staging 的 diagnostics.lua 里 {key} 没开成 true —— "
                                "热重载/截图通道不存在，继续跑只会得到一张全 0 的假表")
        if str(self.scene).startswith(str(ROOT / "configs")):
            raise ScanError("扫描要写的文件落在受版本控制的 configs/ 里，拒跑")

    # ── 采集 ────────────────────────────────────────────────────────────────
    def _tail(self, since: int) -> str:
        with open(self.log, "rb") as f:
            f.seek(since)
            return f.read().decode("utf-8", "replace")

    def _one_shot(self, tag: str) -> Sample:
        self.shot_n += 1
        dst = self.out / f"{tag}_{self.shot_n}.png"
        t = time.monotonic()
        r = regress._rpc(self.port, "/shot", {"file": str(dst)}, timeout=30)
        got = Path(r.get("file") or dst)
        if not got.is_file():
            raise ScanError(f"/shot 没交图（要 {dst}，回包说 {got}）")
        cost = time.monotonic() - t
        if cost > SHOT_COST_LIMIT_S:  # 判据 ③
            raise ScanError(
                f"{tag} 单拍耗时 {cost:.2f}s > {SHOT_COST_LIMIT_S}s（实测正常值 0.29s）——"
                "这一拍里混进了进程级开销（重开引擎 / 卡在帧上），时间预算与结论都不可信")
        return Sample(png=got, sha=regress.file_sha256(got), cost_s=cost)

    def arm(self, tag: str, key: str | None, value: str | None, runs: int = 2,
            confirm=None, rounds_limit: int = 4) -> Arm:
        """切一档并拍到**至少两拍逐位相同**，返回可复现的那一张 + 瞬态账。

        @param key 要改的配置键（嵌套用点号，同 `smoke.patch_lua`）；None = 不改配置直接拍
        @param value lua 字面量（`"{1,2,1}"` / `"true"` / `"0.5"`）
        @param runs 每轮拍几拍（≥2；两拍才谈得上"可复现"）
        @param confirm `confirm(tail: str) -> bool`：这一档**怎么才算生效**（tail = 本档新增
               的日志尾部）。缺省只认"出现了热重载回显行"——它说"重载发生了"，而**接进来的
               是不是我要的那个值**只有调用方知道（键名、带序都在调用方的语义里）。返回
               False = 还没生效，继续等；**要报"生效了但不是我要的"请直接 raise**——等下去
               只会超时，而超时的归因是"没接上"，那是假归因。
        @param rounds_limit 重拍上限。用完仍拿不到可复现的一对 ⟹  raise（本档读数不可信）。
        """
        if key is None and value is not None:
            raise ScanError("给了 value 却没给 key：这一档等于没改配置，读数会全 0")
        since = self.log.stat().st_size
        if key is not None:
            smoke.patch_lua(self.scene, key, value)
            self.reload_waits.append(self._wait_reload(since, confirm))
        else:
            time.sleep(SETTLE_S)

        import collections
        shots: list[Sample] = []
        counts: collections.Counter = collections.Counter()
        rounds = 0
        while rounds < rounds_limit:
            rounds += 1
            for _ in range(max(2, runs)):
                s_ = self._one_shot(tag)
                shots.append(s_)
                counts[s_.sha] += 1
            if counts.most_common(1)[0][1] >= 2:
                break
        else:
            raise ScanError(f"{tag} 连拍 {rounds_limit} 轮仍拿不到逐位相同的两拍"
                            f"（{len(counts)} 种哈希 / 共 {len(shots)} 拍）——"
                            "本机或本构建的截图不确定到无法测量，先量地板 just regress floor")
        sha = counts.most_common(1)[0][0]
        keep = next(s_ for s_ in shots if s_.sha == sha)
        arm = Arm(tag=tag, sha=sha, png=keep.png, shots=shots, rounds=rounds,
                  tail=self._tail(since))
        base = arm.img()
        for n, s_ in enumerate(shots):
            if s_.sha == sha:
                continue
            arm.transients.append((n, str(regress.diff_pixels(base, s_.img()))))
        return arm

    def _wait_reload(self, since: int, confirm) -> float:
        """等这一档真的生效；返回等了多久。`confirm` 的契约见 `arm` 的形参注释。"""
        t0 = time.monotonic()
        deadline = t0 + RELOAD_TIMEOUT_S
        seen = ""
        while time.monotonic() < deadline:
            seen = self._tail(since)
            if RELOAD_LINE in seen and (confirm is None or confirm(seen)):
                time.sleep(SETTLE_S)
                return time.monotonic() - t0
            time.sleep(0.05)
        raise ScanError(
            f"改配置后 {RELOAD_TIMEOUT_S:.0f}s 内没等到热重载生效"
            f"（新增日志尾部 = {seen[-200:]!r}）——这个键没接进热重载白名单"
            f"（rgl/main_wiring.cppm 的 scene.lua 回调），或监视目录不是 staging"
            f"（日志 {self.log}）")


def cost_summary(scan: Scanner) -> str:
    """把通道自身的成本说清楚（**读数**，不是判据；判据在 arm 里已经钉过）。"""
    n = len(scan.reload_waits)
    if not n:
        return "[cfgscan] 本次没换过配置（0 档）"
    total = sum(scan.reload_waits)
    return (f"[cfgscan] 换档 {n} 次，切档总耗时 {total:.2f}s"
            f"（均 {total / n:.2f}s/档，含等回显 + 稳定 {SETTLE_S}s）")


def transient_report(arms: list, limit_pct: float = 20.0) -> tuple[str, bool]:
    """把"多少档撞到瞬态"汇总成一句读数 + 是否越限（调用方拿去判红）。

    为什么要设上限而不是逐档判红：瞬态是**采集通道**的属性，单档撞上是运气；但撞面的比例
    高到某个程度就说明本机/本构建已经不适合做逐位测量（那时正确动作是去量地板、查驱动，
    而不是把表读完）。上限给 20% 是拍的：实测 2/56 = 3.6%，而"每五档重拍一次"已经说明
    测量环境本身在漂。
    """
    n = len(arms)
    hit = [a for a in arms if a.rounds > 1]
    pct = 100.0 * len(hit) / n if n else 0.0
    txt = (f"瞬态漂移 {len(hit)}/{n} 档（{pct:.1f}%）"
           + ("：" + "、".join(f"{a.tag} 差 {d}" for a in hit for _, d in a.transients[:1])
              if hit else ""))
    return txt, pct > limit_pct
