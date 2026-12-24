#!/usr/bin/env python3
"""`just velocity-check` 的实现体：D 批物体速度的**闭式包络门**（stdlib-only）。

口径（不是「跑通就算过」，是「中位 vy 落在闭式包络内」，出处 docs/在飞帧_plan.md §4.2.4）：

  1. 确定性激励 `configs/scenes/velocity_rigid_up.lua`（entities[].motion 帧号驱动，零墙钟物理），
     aa="fsr" 且**不显式写 object_motion** ⟹ 门由 aa 蕴含打开（顺带守 ① 的默认语义）；
  2. 两个 headless 进程分别钉帧 64：`/readback` 取 velocity raw `.bin`（精确 FP16），
     `/shotburst` 取 object_id PNG（球 = id 2）。**必须两个进程**：同一 endpoint 的锚已过就
     响亮拒（debug_rpc_readback.cppm:154），而 readback / shotburst 互斥（burstPending 会用 409
     挡住后发者），所以无法在同一进程同时钉同一帧；场景是帧号驱动的，跨进程同帧逐位同；
  3. 判据只吃 `imgqa attachment-stats --vel … --mask … --mask-id 2` 的 medY；不读 log 拉伸 PNG；
  4. 期望值来自同帧 `MOVED_ORACLE`（闭式 dUv + 内容位移），不是抄被测附件：
       vy = dUv.y * H + (cCur.y - cPrev.y)，H = 720（1280×720 档）；
  5. 判据 |measured − expected| ≤ 0.98 px。包络不是拟合：球半径 0.5 m / 视深 z∈[9.2,10.2] m、
     f = 720/(2·tan22.5°) = 869.12 px，Δ≈0.125 m/帧 ⟹ v(z)≈[11.1,12.3] px，取全视深跨度，
     再计 fp16@13px ULP 0.0078（推导与实测 Δvy 0.877/0.098 → docs/在飞帧_plan.md §4.2.4）。

纪律：headless、不开窗口、专用端口从 8981 起的一对（采集 base / object_id base+100）、
只按自己 Popen 的 PID 收尸、**绝不 pkill**；起跑前确认 `just build` 的 BUILD_RC=0
（just 配方先跑 check-run-ready，二进制/配置/SPV 缺一即响亮失败）。

退出码：0 = PASS（中位 vy 落在包络内）；非 0 = FAIL（量不到 / 超包络 / 前置不满足）。
"""
from __future__ import annotations

import json
import os
import re
import shutil
import socket
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import regress  # noqa: E402  RPC / 等帧 / 等端口（stdlib-only 采集层）
import smoke  # noqa: E402  配置 staging / 引擎可执行名

ROOT = smoke.ROOT
BUILD_RGL = smoke.BUILD_RGL
IMGQA = ROOT / "build/tools/imgqa/imgqa"
SCENE = "velocity_rigid_up"
FRAME = 64
SIZE = (1280, 720)
MASK_ID = 2          # proc_sphere 是 entities[1] ⟹ object_id = index+1 = 2
ENVELOPE_PX = 0.98   # 出处见模块 docstring / docs/在飞帧_plan.md §4.2.4
PORT_FIRST = 8981   # 专用端口段起点；TIME_WAIT 会让固定口短时不可绑，向上找一对空闲口
SCRATCH = BUILD_RGL / ".velocity_check"
ORACLES = re.compile(
    # T1b-1：日志字段从 frame= 改成 step=（步号是动画/灯/刚体激励的唯一自变量；
    # QA deterministic 档 1 步/帧，故 FRAME=64 仍对应 step=64）。
    r"MOVED_ORACLE step=(\d+) slot=(\d+) dUv=\(([-+\d.eE]+),([-+.\d.eE]+)\) "
    r"cCur=\(([-+\d.eE]+),([-+.\d.eE]+)\) cPrev=\(([-+\d.eE]+),([-+.\d.eE]+)\)")


class CheckFail(Exception):
    """前置不满足或判据不成立；调用方转成非 0 退出码。"""


def port_bindable(port: int) -> bool:
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def ports_free_or_die() -> tuple[int, int]:
    """从 8981 起找一对空闲口（采集 / object_id）。只检查不清理（不 pkill 是硬纪律）。
    固定口在连跑两次时会撞上一次自己的 TIME_WAIT（引擎 listener 没置 SO_REUSEADDR），
    所以「专用端口」是**段**不是死数；向上挪一个口比等 60s 的 TIME_WAIT 更可靠。
    """
    if subprocess.run(["pgrep", "-cx", "rgl"], capture_output=True, text=True).stdout.strip() != "0":
        raise CheckFail("已有 rgl 进程在跑（pgrep -cx rgl ≠ 0）；本工具只按自己 Popen 的 PID 收尸")
    for base in range(PORT_FIRST, PORT_FIRST + 20):
        if port_bindable(base) and port_bindable(base + 100):
            return base, base + 100
    raise CheckFail(f"{PORT_FIRST}..{PORT_FIRST + 19} 没有一对空闲专用口")


def stage(port: int) -> Path:
    smoke.stage_configs(from_build=False, size=SIZE, render_scale=None,
                        aa="fsr", fsr_temporal=True, fsr_jitter=True,
                        config_base=ROOT / "configs", rpc_port=port,
                        overrides=[
                            f'playground:profiles.default.scene_profile="{SCENE}"',
                            "runtime:rtgi.di=true",
                            "diagnostics:frame_stats=1",
                            "diagnostics:picking=true",
                            # T1b-1：本门禁是 QA 式闭式对拍——激励须 1 步/帧，绝对帧锚 64
                            # 才对应 oracle 的步号 64。出厂档已改 realtime（墙钟折算步数），
                            # 这里显式覆盖成 deterministic 以保住旧判据语义（不动期望锚）。
                            'sim:mode="deterministic"',
                            # 刻意不写 velocity.object_motion：aa=fsr 蕴含开，本门禁顺带守 ①
                        ])
    return Path(smoke.STAGING)


def start_engine(cfgdir: Path, port: int, logname: str) -> tuple[subprocess.Popen, object]:
    log = (BUILD_RGL / logname).open("w", encoding="utf-8", errors="replace")
    env = dict(os.environ, RGL_CONFIG_DIR=str(cfgdir))
    proc = subprocess.Popen([f"./{smoke.EXE_NAME}"], cwd=BUILD_RGL, env=env,
                            stdout=log, stderr=subprocess.STDOUT)
    try:
        regress._wait_rpc(port, proc, 120, log_hint=str(BUILD_RGL / logname))
    except Exception:
        log.close()
        if proc.poll() is None:
            proc.kill()
        proc.wait(timeout=10)
        raise
    return proc, log


def stop_engine(proc: subprocess.Popen, log, port: int) -> None:
    try:
        regress._rpc(port, "/quit", {})
    except Exception:
        pass
    try:
        proc.wait(timeout=20)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=10)
    finally:
        log.close()


def resolve_file(value: str) -> Path:
    p = Path(value)
    return p if p.is_absolute() else BUILD_RGL / p


def oracle_vy() -> tuple[float, str]:
    """同帧 MOVED_ORACLE 的闭式 vy（期望值独立于被测附件）。"""
    text = (BUILD_RGL / "velocity_check_engine.log").read_text(encoding="utf-8", errors="replace")
    hit = None
    for m in ORACLES.finditer(text):
        if int(m.group(1)) == FRAME and int(m.group(2)) == 1:
            hit = m
    if hit is None:
        raise CheckFail(f"日志里没有 MOVED_ORACLE step={FRAME} slot=1（门没开 / 激励没动 / 步号漂移）")
    duy, ccur, cprev = float(hit.group(4)), float(hit.group(6)), float(hit.group(8))
    vy = duy * SIZE[1] + (ccur - cprev)
    return vy, (f"dUv.y={duy:+.9f} cCur.y={ccur:.5f} cPrev.y={cprev:.5f} "
                f"⟹ {duy:+.9f}×{SIZE[1]} + ({ccur:.5f}−{cprev:.5f})")


def main() -> int:
    try:
        if not (BUILD_RGL / smoke.EXE_NAME).is_file() or not IMGQA.is_file():
            raise CheckFail("引擎或 imgqa 不在场；先 `just build && just tools-build`（BUILD_RC 必须 = 0）")
        port, id_port = ports_free_or_die()
        if SCRATCH.exists():
            shutil.rmtree(SCRATCH)
        SCRATCH.mkdir(parents=True)

        # ① velocity raw（精确 FP16）—— 采集进程
        cfg1 = stage(port)
        proc1, log1 = start_engine(cfg1, port, "velocity_check_engine.log")
        try:
            # 🔴 必须**先发请求再等锚**：start_frame 是绝对帧号，锚已过就 409 响亮拒
            # （debug_rpc_readback.cppm:154）。RPC 一起来就登记，帧首钩子会在 64 帧才落盘。
            r = regress._rpc(port, "/readback", {
                "dir": str(SCRATCH), "prefix": "v_", "start_frame": FRAME,
                "attachments": ["velocity"]}, timeout=120)
            vbin = [resolve_file(f) for f in r["files"] if f.endswith("velocity.bin")]
            if len(vbin) != 1 or not vbin[0].is_file():
                raise CheckFail(f"/readback 没拿到唯一 velocity.bin：{r.get('files')}")
        finally:
            stop_engine(proc1, log1, port)

        # ② object_id PNG（同帧、第二进程；理由见模块 docstring）
        cfg2 = stage(id_port)
        proc2, log2 = start_engine(cfg2, id_port, "velocity_check_id_engine.log")
        try:
            r2 = regress._rpc(id_port, "/shotburst", {
                "n": 1, "start_frame": FRAME, "dir": str(SCRATCH),
                "prefix": "id", "attachment": "object_id"}, timeout=120)
            idp = [resolve_file(f) for f in r2["files"] if f.endswith(".png")]
            if len(idp) != 1 or not idp[0].is_file():
                raise CheckFail(f"/shotburst 没拿到唯一 object_id PNG：{r2.get('files')}")
        finally:
            stop_engine(proc2, log2, id_port)

        # ③ 量具出读数（不自己解码 .bin/PNG，判据只有 imgqa 一份）
        stats_json = SCRATCH / "attachment_stats.json"
        cmd = [str(IMGQA), "attachment-stats", "--vel", str(vbin[0]),
               "--mask", str(idp[0]), "--mask-id", str(MASK_ID),
               "--json", str(stats_json)]
        done = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        sys.stdout.write(done.stdout)
        if done.returncode != 0 or not stats_json.is_file():
            raise CheckFail(f"imgqa attachment-stats 失败（rc={done.returncode}）：{done.stderr[-400:]}")
        s = json.loads(stats_json.read_text())
        if not s.get("validPx") or not s.get("maskPx"):
            raise CheckFail(f"掩膜为空（maskPx={s.get('maskPx')}）——object_id id={MASK_ID} 不在图里？")
        measured = float(s["medY"])

        # ④ 闭式期望 + 包络判定
        expected, oracle_detail = oracle_vy()
        delta = abs(measured - expected)
        print(f"[velocity-check] 激励={SCENE} 帧={FRAME} 尺寸={SIZE[0]}x{SIZE[1]} "
              f"aa=fsr（object_motion 未配置 = aa 蕴含开）")
        print(f"[velocity-check] imgqa medY={measured:+.6f} px（maskPx={s['maskPx']} "
              f"validPx={s['validPx']} mask_id={MASK_ID}）")
        print(f"[velocity-check] MOVED_ORACLE step={FRAME} slot=1 {oracle_detail} "
              f"= {expected:+.6f} px")
        print(f"[velocity-check] |Δvy|={delta:.6f} px ≤ {ENVELOPE_PX} px → ", end="")
        if delta > ENVELOPE_PX:
            print("FAIL")
            raise CheckFail("中位 vy 落在闭式包络外——prepass 没写/写错物体速度，或量具口径漂了")
        print("PASS")
        print("[velocity-check] 包络来源：docs/在飞帧_plan.md §4.2.4 —— 球视深 z∈[9.2,10.2] m、"
              "f=869.12 px、Δ≈0.125 m/帧 ⟹ 全视深跨度 0.98 px（fp16@13px ULP 0.0078 已含）；"
              "判据是闭式包络，不是「跑通就算过」")
        return 0
    except CheckFail as exc:
        print(f"[velocity-check] FAIL：{exc}", file=sys.stderr)
        return 2
    except Exception as exc:  # 采集层异常也必须是非 0，不能静默 PASS
        print(f"[velocity-check] FAIL（采集异常）：{type(exc).__name__}: {exc}", file=sys.stderr)
        return 3


if __name__ == "__main__":
    sys.exit(main())
