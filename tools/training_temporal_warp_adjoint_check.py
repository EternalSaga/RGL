#!/usr/bin/env python3
"""training_temporal_warp_adjoint_check —— 阶段 4 切片 3a dev-only **时间维 warp 转置 adjoint**
（K>1 TBPTT 的 prev-out 历史边种子 `training_prev_out_dgrad` + l2_temporal 图内三 pass）真 GPU
夹具（stdlib-only）。

口径（判据本体在引擎图内；本脚本只编排 + CPU f64 精确转置镜像对拍）：
  1. 复用 `gt-dynamic-seq-v1` 合成数据集（`tools/training_temporal_loss_check.py` 的写法），开
     `loss="l2_temporal"` 跑 `build/kdx/kdx` headless，用 `/readback` 读 `training_prev_out_dgrad`
     + `training_temporal_diff`？——⚠ `training_temporal_diff` 不在 `/readback` 白名单（28 枚
     末尾 = training_velocity；切片 3a 只加 dgrad → 29 枚），所以本夹具与既有夹具同法：diff 由
     读回的 out/gt/prev_out/prev_gt/velocity 用 CPU 镜像重建，并同时用它校验 GPU 的 dloss（K=1）。
  2. CPU f64 精确转置（与 `training_math_temporal.slang` / 前向 loss 同口径）：
       Δp = out_t − warp(prev_out), Δg = gt_t − warp(prev_gt), diff = Δp−Δg
       dL/dprev_out[p] = − Σ_q w_{q→p} · sign(diff(q)) · λ_T / (3·N_valid)
     负号来自 Δp = out − warp(prev)（`training_temporal_dloss` 的 dL/dout 带 +）。有效位/
     velocity 采样/双线性 tap/clamp-to-edge/出帧判据逐式同 `training_math_temporal.slang`。
  3. `--selftest`（纯 CPU，毫秒级）：阳性场景（identity/整数平移/分数平移/大速度出帧/部分
     invalid/全 invalid/clamp 边界/render_scale 缩放）+ 定向有限差分 `Σ dprev·δ` vs
     `(L(prev+εδ)−L(prev−εδ))/2ε`（多样本确定性 seed）+ 反锚（漏负号 / 漏 valid / 速度符号
     反 / 缩放错 / forward-warp 冒充转置 / 分母错 / λ 守卫漏 / 重叠合并丢项）必红。
  4. 真 GPU 读数（每次独立进程；读数落 `build/training_fixture_warp_adjoint/`）：
     · 5+ 场景：identity（dgrad 全 0）、分数平移、部分 invalid、大位移出帧、λ=0（全 0）、
       全 invalid（N_valid=0 → 全 0）、render_scale=0.75（velocity 网格映射/缩放）；
       每场景 GPU `training_prev_out_dgrad` 与 CPU 精确转置逐通道 max abs/rel 误差在预算内；
       同时 CPU 镜像校验 `training_dloss`/`loss_readout`（K=1 行为不变）；
     · 两跑逐位一致（同配置独立进程全部回读附件 SHA256 相同，特别含 dgrad）；
     · 新 pass 不改变 loss/dparams：K=1 loss/dloss 与 CPU 镜像一致（既有
       `training_temporal_loss_check.py` 重跑另证 loss/dgrad 未混入）。

退出码：0 = 全部通过；1 = 前置/采集/数值/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD_KDX = ROOT / "build" / "kdx"
EXE = BUILD_KDX / "kdx"
OUT = ROOT / "build" / "training_fixture_warp_adjoint"
STAGING = BUILD_KDX / ".training_warp_adjoint_staging"
WIDTH, HEIGHT = 320, 180
DEFAULT_LAMBDA = 0.05

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402
import training_temporal_loss_check as base  # noqa: E402

READBACK_ATTACHMENTS = ["upscale_out", "training_gt", "training_dloss",
                        "training_loss_readout", "training_dparams_readout",
                        "training_prev_out", "training_prev_gt", "training_velocity",
                        "training_prev_out_dgrad"]
EXPECTED_TEMPORAL_PASSES = base.EXPECTED_TEMPORAL_PASSES + [
    "training_temporal_prev_out_clear", "training_temporal_prev_out_adjoint",
    "training_temporal_prev_out_finalize"]
EXPECTED_TEMPORAL_ATTACHMENTS = base.EXPECTED_TEMPORAL_ATTACHMENTS + [
    "training_prev_out_dgrad", "training_prev_out_dgrad_accum"]

# GPU vs CPU 预算：dgrad 量级 ~λ/(3N)（320×180 全有效 ~2.9e-7），定点量化 + fp32 舍入
# 应远小于 1e-5 相对；绝对下限给 2e-12 兜住 ~1e-14 级噪声。
ADJOINT_ABS_TOL = 2e-12
ADJOINT_REL_TOL = 1e-4


class CheckError(RuntimeError):
    pass


# ══════════════════════════════════════════════════════════════ CPU f64 精确转置
def reference_prev_out_adjoint(out, gt, prev_out, prev_gt, vel, ow, oh, vw, vh, lam,
                               active=True, vel_scale=None) -> dict:
    """CPU f64 精确转置（与 training_math_temporal.slang 同口径 + 负号）。返回 dprev/diffs。"""
    n = ow * oh
    dprev = [0.0] * (n * 4)
    diffs = [None] * n
    taps: list = [None] * n
    n_valid = 0
    temporal_sum = 0.0
    if active and math.isfinite(lam):
        for y in range(oh):
            for x in range(ow):
                valid, vx, vy = base.sample_velocity(vel, vw, vh, x, y, ow, oh, vel_scale)
                if not valid:
                    continue
                sx = x + vx
                sy = y + vy
                if not (math.isfinite(sx) and math.isfinite(sy)):
                    continue
                if sx < 0.0 or sx > ow - 1 or sy < 0.0 or sy > oh - 1:
                    continue
                tap = base.bilinear_tap(sx, sy, ow, oh)
                po = base.sample_bilinear(prev_out, ow, oh, tap)
                pg = base.sample_bilinear(prev_gt, ow, oh, tap)
                b = (y * ow + x) * 4
                d = tuple((out[b + c] - po[c]) - (gt[b + c] - pg[c]) for c in range(3))
                if not all(math.isfinite(v) for v in d) or not all(
                        math.isfinite(v) for v in po) or not all(math.isfinite(v) for v in pg):
                    continue
                idx = y * ow + x
                diffs[idx] = d
                taps[idx] = tap
                temporal_sum += abs(d[0]) + abs(d[1]) + abs(d[2])
                n_valid += 1
    temporal_mean = temporal_sum / (3.0 * n_valid) if active and n_valid > 0 else 0.0
    if active and n_valid > 0 and math.isfinite(lam) and lam != 0.0:
        scale = -lam / (3.0 * n_valid)
        for idx, d in enumerate(diffs):
            if d is None:
                continue
            x0, y0, x1, y1, w00, w10, w01, w11 = taps[idx]
            for (px, py, w) in ((x0, y0, w00), (x1, y0, w10),
                                (x0, y1, w01), (x1, y1, w11)):
                if w == 0.0:
                    continue
                b = (py * ow + px) * 4
                for c in range(3):
                    dprev[b + c] += w * base.ref_sign(d[c]) * scale
    return {"dprev": dprev, "diffs": diffs, "n_valid": n_valid,
            "temporal_sum": temporal_sum, "temporal_mean": temporal_mean}


def compare_adjoint(ref_dprev: list[float], got_dprev: list[float],
                    abs_tol: float, rel_tol: float, check_alpha: bool = True
                    ) -> tuple[list[str], dict]:
    errors: list[str] = []
    max_abs = 0.0
    max_rel = 0.0
    if len(ref_dprev) != len(got_dprev):
        return [f"dprev 元素数 {len(got_dprev)} ≠ {len(ref_dprev)}"], {}
    n = len(ref_dprev) // 4
    for i in range(n):
        b = i * 4
        for c in range(3):
            exp = ref_dprev[b + c]
            got = got_dprev[b + c]
            if not math.isfinite(got):
                errors.append(f"dprev 非有限 @pixel {i} ch{c}")
                continue
            delta = abs(got - exp)
            max_abs = max(max_abs, delta)
            denom = max(abs(exp), 1e-30)
            max_rel = max(max_rel, delta / denom if delta > 0 else 0.0)
            if delta > abs_tol + rel_tol * abs(exp):
                errors.append(f"dprev 超容差 @pixel {i} ch{c}: got={got!r} "
                              f"ref={exp!r} diff={delta!r}")
                if len(errors) > 8:
                    break
        if check_alpha and abs(got_dprev[b + 3]) > abs_tol:
            errors.append(f"dprev alpha 非 0 @pixel {i}: {got_dprev[b + 3]!r}")
        if len(errors) > 8:
            break
    return errors, {"max_abs_diff": max_abs, "max_rel_diff": max_rel}


def _dot_ignoring_alpha(a: list[float], b: list[float]) -> float:
    return sum(x * y for i, (x, y) in enumerate(zip(a, b)) if i % 4 != 3)


def _directional_fd(out, gt, prev_out, prev_gt, vel, ow, oh, vw, vh, lam, delta,
                    eps: float = 1e-6, active: bool = True, vel_scale=None) -> float:
    plus = [p + eps * d for p, d in zip(prev_out, delta)]
    minus = [p - eps * d for p, d in zip(prev_out, delta)]
    lp = base.reference_temporal(out, gt, plus, prev_gt, vel, ow, oh, vw, vh, lam,
                                 active=active, vel_scale=vel_scale)["loss"]
    lm = base.reference_temporal(out, gt, minus, prev_gt, vel, ow, oh, vw, vh, lam,
                                 active=active, vel_scale=vel_scale)["loss"]
    return (lp - lm) / (2.0 * eps)


def _lcg_pixels(w: int, h: int, seed: int) -> list[float]:
    state = seed & 0xFFFFFFFF
    vals: list[float] = []
    for _ in range(w * h):
        row = []
        for _c in range(3):
            state = (1664525 * state + 1013904223) & 0xFFFFFFFF
            row.append(float(state >> 8) / float(1 << 24))
        vals.extend(row + [1.0])
    return vals


def _delta_field(w: int, h: int, seed: int) -> list[float]:
    state = seed & 0xFFFFFFFF
    vals: list[float] = []
    for _ in range(w * h):
        row = []
        for _c in range(3):
            state = (1664525 * state + 1013904223) & 0xFFFFFFFF
            row.append((float(state >> 8) / float(1 << 24)) * 2.0 - 1.0)
        vals.extend(row + [0.0])
    return vals


# ══════════════════════════════════════════════════════════════ 数据/引擎编排
def stage_training_configs(dataset: Path, port: int, loss: str,
                           temporal_weight: float | None, frame_index: int = 1,
                           render_scale: float | None = None) -> None:
    smoke.STAGING = STAGING
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=render_scale,
                        aa="fsr", fsr_temporal=False, fsr_jitter=False, rpc_port=port)
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.realtime", "false")
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.denoise_shape", "false")
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.denoise_split_tail", "false")
    (STAGING / "subsystems.lua").write_text(
        '--!role config engine\nreturn {\n'
        '    { name = "shader_playground", config = "playground.lua" },\n'
        '    { name = "training", config = "training.lua" },\n'
        '}\n', encoding="utf-8")
    text = ('--!role config engine\nreturn {\n'
            '    enabled = true,\n'
            f'    dataset = "{dataset.as_posix()}",\n'
            f'    frame_index = {frame_index},\n'
            f'    loss = "{loss}",\n')
    if temporal_weight is not None:
        text += f'    temporal_weight = {temporal_weight:.17g},\n'
    text += '}\n'
    (STAGING / "training.lua").write_text(text, encoding="utf-8")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def run_once(tag: str, port: int, log_path: Path, out_dir: Path) -> dict:
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)
    env = dict(smoke.engine_env(False))
    with open(log_path, "w", encoding="utf-8", errors="replace") as logf:
        proc = subprocess.Popen([str(EXE)], cwd=BUILD_KDX, env=env,
                                stdout=logf, stderr=subprocess.STDOUT)
        rpc_alive = False
        try:
            deadline = time.monotonic() + 120
            regress._wait_rpc(port, proc, 120, log_hint=str(log_path))
            rpc_alive = True
            regress._wait_frame(port, 6, proc,
                                int(max(1, deadline - time.monotonic())),
                                poll=0.01, tolerant=True)
            reply = smoke.rpc(port, "/readback",
                              {"dir": str(out_dir), "prefix": "tw_",
                               "attachments": READBACK_ATTACHMENTS}, timeout=60)
            state = smoke.rpc(port, "/state", None, timeout=30)
        finally:
            quit_err = smoke.quit_and_wait(proc, port, rpc_alive)
        log = log_path.read_text(encoding="utf-8", errors="replace")
        if quit_err:
            raise CheckError(f"{tag}: {quit_err}")
    err_lines = [line for line in log.splitlines() if line.startswith("[error]")]
    if err_lines:
        raise CheckError(f"{tag}: 引擎日志有 error 行：{err_lines[0]}")
    if not reply.get("ok"):
        raise CheckError(f"{tag}: /readback 回包 !ok: {reply}")
    manifest_path = Path(reply["manifest"])
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    by_name = {a["name"]: out_dir / a["file"] for a in manifest["attachments"]}
    for want in READBACK_ATTACHMENTS:
        if want not in by_name:
            raise CheckError(f"{tag}: /readback 缺附件 {want}（manifest={manifest_path}）")
    caps = state.get("capabilities", {})
    pass_names = [p.get("name") for p in caps.get("passes", []) if isinstance(p, dict)]
    att_names = [a.get("name") for a in caps.get("attachments", []) if isinstance(a, dict)]
    for want in EXPECTED_TEMPORAL_PASSES:
        if want not in pass_names:
            raise CheckError(f"{tag}: /state 图里缺时域/转置 pass '{want}'")
    for want in EXPECTED_TEMPORAL_ATTACHMENTS:
        if want not in att_names:
            raise CheckError(f"{tag}: /state 能力段缺训练附件 {want}")
    return {"tag": tag, "log": str(log_path), "manifest": str(manifest_path),
            "by_name": by_name,
            "shas": {n: sha256_bytes(by_name[n].read_bytes())
                     for n in READBACK_ATTACHMENTS},
            "frame": state.get("frame", -1)}


def read_reading(run: dict, ow: int = WIDTH, oh: int = HEIGHT) -> dict:
    def parse(name):
        return base.parse_raw(run["by_name"][name])

    out_meta, out_pay = parse("upscale_out")
    gt_meta, gt_pay = parse("training_gt")
    dloss_meta, dloss_pay = parse("training_dloss")
    ro_meta, ro_pay = parse("training_loss_readout")
    dp_meta, dp_pay = parse("training_dparams_readout")
    po_meta, po_pay = parse("training_prev_out")
    pg_meta, pg_pay = parse("training_prev_gt")
    vel_meta, vel_pay = parse("training_velocity")
    dg_meta, dg_pay = parse("training_prev_out_dgrad")
    if (out_meta["width"], out_meta["height"]) != (ow, oh):
        raise CheckError(f"upscale_out 尺寸 {out_meta['width']}x{out_meta['height']} 不符")
    for name, meta in (("training_dloss", dloss_meta), ("training_prev_out", po_meta),
                       ("training_prev_gt", pg_meta), ("training_prev_out_dgrad", dg_meta)):
        if (meta["width"], meta["height"]) != (ow, oh):
            raise CheckError(f"{name} 尺寸 {meta['width']}x{meta['height']} 不符")
    if (ro_meta["width"], ro_meta["height"]) != (1, 1):
        raise CheckError("training_loss_readout 不是 1x1")
    if (dp_meta["width"], dp_meta["height"]) != (3, 1):
        raise CheckError("training_dparams_readout 不是 3x1")
    if dg_meta["format"] != "rgba32_sfloat":
        raise CheckError(f"training_prev_out_dgrad 格式 {dg_meta['format']} 不是 rgba32_sfloat")
    out = base.decode_f16(out_pay)
    gt = base.decode_f32(gt_pay)
    dloss = base.decode_f32(dloss_pay)
    readout = base.decode_f32(ro_pay)
    dp = base.decode_f32(dp_pay)
    prev_out = base.decode_f16(po_pay)
    prev_gt = base.decode_f32(pg_pay)
    vel = base.decode_f32(vel_pay)
    dgrad = base.decode_f32(dg_pay)
    if len(gt) != ow * oh * 4 or len(dgrad) != ow * oh * 4:
        raise CheckError("GT/dgrad 元素数不符")
    if len(readout) != 4 or len(dp) != 12:
        raise CheckError("readout payload 元素数不符（loss=4 / dparams=12）")
    return {"out": out, "gt": gt, "dloss": dloss, "prev_out": prev_out,
            "prev_gt": prev_gt, "vel": vel, "vel_w": vel_meta["width"],
            "vel_h": vel_meta["height"], "dgrad": dgrad, "loss": readout[0],
            "sumSq": readout[1], "normalizer": readout[2], "n_valid": readout[3],
            "dparams": dp, "sha": run["shas"]}


def evaluate_run(tag: str, reading: dict, lam: float, ow: int = WIDTH, oh: int = HEIGHT,
                 active: bool = True) -> dict:
    """CPU 镜像对拍：K=1 loss/dloss（既有行为）+ 切片 3a dgrad 精确转置。"""
    ref_fwd = base.reference_temporal(reading["out"], reading["gt"], reading["prev_out"],
                                      reading["prev_gt"], reading["vel"], ow, oh,
                                      reading["vel_w"], reading["vel_h"], lam,
                                      active=active)
    gpu_view = {"loss": reading["loss"], "sumSq": reading["sumSq"],
                "normalizer": reading["normalizer"], "n_valid": reading["n_valid"],
                "dloss": reading["dloss"]}
    fwd_errs, fwd_summary = base.compare_reading(ref_fwd, gpu_view)
    if fwd_errs:
        raise CheckError(f"{tag}: K=1 loss/dloss CPU 镜像不符: " + "；".join(fwd_errs[:4]))
    ref_adj = reference_prev_out_adjoint(
        reading["out"], reading["gt"], reading["prev_out"], reading["prev_gt"],
        reading["vel"], ow, oh, reading["vel_w"], reading["vel_h"], lam, active=active)
    adj_errs, adj_summary = compare_adjoint(
        ref_adj["dprev"], reading["dgrad"], ADJOINT_ABS_TOL, ADJOINT_REL_TOL)
    if adj_errs:
        raise CheckError(f"{tag}: dgrad 与 CPU 精确转置不符: " + "；".join(adj_errs[:4]))
    if abs(ref_adj["n_valid"] - reading["n_valid"]) > 0.5:
        raise CheckError(f"{tag}: N_valid 读数 {reading['n_valid']} ≠ CPU {ref_adj['n_valid']}")
    summary = {"tag": tag, "n_valid": ref_adj["n_valid"],
               "gpu_n_valid": reading["n_valid"],
               "cpu_temporal_mean": ref_adj["temporal_mean"],
               "gpu_loss": reading["loss"],
               "forward_errors": [], "adjoint_errors": [],
               "adjoint": adj_summary,
               "dgrad_max_abs": max(abs(v) for v in reading["dgrad"]),
               "dgrad_nonzero_values": sum(1 for v in reading["dgrad"] if v != 0.0)}
    return summary


# ══════════════════════════════════════════════════════════════ 真 GPU 夹具
def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    OUT.mkdir(parents=True, exist_ok=True)
    runs: dict[str, dict] = {}
    readings: dict[str, dict] = {}
    summaries: dict[str, dict] = {}

    def do_run(tag: str, dataset: Path, lam: float | None, *, loss="l2_temporal",
               frame_index: int = 1, render_scale: float | None = None,
               ow: int = WIDTH, oh: int = HEIGHT, vel_w: int | None = None,
               vel_h: int | None = None, active: bool = True) -> dict:
        port = smoke.pick_rpc_port()
        stage_training_configs(dataset, port, loss, lam, frame_index, render_scale)
        log_path = OUT / f"engine_{tag}.log"
        run = run_once(tag, port, log_path, OUT / tag)
        reading = read_reading(run, ow, oh)
        if vel_w is not None and (reading["vel_w"], reading["vel_h"]) != (vel_w, vel_h):
            raise CheckError(f"{tag}: training_velocity 尺寸 "
                             f"{reading['vel_w']}x{reading['vel_h']} ≠ {vel_w}x{vel_h}")
        runs[tag] = run
        readings[tag] = reading
        summaries[tag] = evaluate_run(tag, reading, lam if lam is not None else 0.0,
                                      ow, oh, active=active)
        print(f"[training_temporal_warp_adjoint_check] {tag}: "
              f"N={summaries[tag]['n_valid']} loss={reading['loss']:.9g} "
              f"dgrad_max={summaries[tag]['dgrad_max_abs']:.9g} "
              f"adj_max_abs={summaries[tag]['adjoint']['max_abs_diff']:.3g}")
        return reading

    zero_vel_valid = base.make_velocity(WIDTH, HEIGHT, lambda x, y: (0.0, 0.0, 1.0))
    gt0 = base.make_gt_pixels(WIDTH, HEIGHT)
    gt1 = base.make_gt_pixels(WIDTH, HEIGHT, (0.35, -0.20, 0.10))

    # 1) identity：两帧 GT 相同 + velocity 0（静态帧 out==prev_out、Δp=Δg=0）→ dgrad 全 0。
    id_ds = OUT / "dataset_identity"
    base.write_dataset(id_ds, gt0, gt0, zero_vel_valid)
    id_read = do_run("identity", id_ds, DEFAULT_LAMBDA, vel_w=WIDTH, vel_h=HEIGHT)
    if any(v != 0.0 for v in id_read["dgrad"]):
        raise CheckError("identity: dgrad 非全 0（Δp−Δg=0 时 sign=0）")

    # 2) 分数平移：v=(1.5,0.5) 全有效 → 4-corner 加权 scatter + 部分出帧。
    frac_ds = OUT / "dataset_fractional"
    frac_vel = base.make_velocity(WIDTH, HEIGHT, lambda x, y: (1.5, 0.5, 1.0))
    base.write_dataset(frac_ds, gt0, gt1, frac_vel)
    frac_read = do_run("fractional", frac_ds, DEFAULT_LAMBDA, vel_w=WIDTH, vel_h=HEIGHT)
    if summaries["fractional"]["dgrad_nonzero_values"] == 0:
        raise CheckError("fractional: dgrad 全 0（夹具无分辨力）")

    # 3) 部分 invalid（最近邻 .z 门）：x+y%5==0 无效，仍分数平移。
    part_ds = OUT / "dataset_partial_invalid"
    part_vel = base.make_velocity(WIDTH, HEIGHT,
                                  lambda x, y: (1.5, 0.5, 0.0 if (x + 2 * y) % 5 == 0 else 1.0))
    base.write_dataset(part_ds, gt0, gt1, part_vel)
    do_run("partial_invalid", part_ds, DEFAULT_LAMBDA, vel_w=WIDTH, vel_h=HEIGHT)
    if not (0 < summaries["partial_invalid"]["n_valid"] < WIDTH * HEIGHT):
        raise CheckError(f"partial_invalid: N_valid={summaries['partial_invalid']['n_valid']}"
                         " 不在 (0, W*H)")

    # 4) 大位移出帧：v=(-200,0) → 左侧 200 列全部出帧，N_valid = 120*180。
    far_ds = OUT / "dataset_large_out_of_frame"
    far_vel = base.make_velocity(WIDTH, HEIGHT, lambda x, y: (-200.0, 0.0, 1.0))
    base.write_dataset(far_ds, gt0, gt1, far_vel)
    do_run("large_out_of_frame", far_ds, DEFAULT_LAMBDA, vel_w=WIDTH, vel_h=HEIGHT)
    exp_far_n = (WIDTH - 200) * HEIGHT
    if summaries["large_out_of_frame"]["n_valid"] != exp_far_n:
        raise CheckError(f"large_out_of_frame: N_valid="
                         f"{summaries['large_out_of_frame']['n_valid']} ≠ {exp_far_n}")

    # 5) λ=0：同一冻结差分场景 → dgrad 全 0、loss 退化空间 L2。
    lam0_ds = OUT / "dataset_lambda_zero"
    base.write_dataset(lam0_ds, gt0, gt1, zero_vel_valid)
    lam0_read = do_run("lambda_zero", lam0_ds, 0.0, vel_w=WIDTH, vel_h=HEIGHT)
    if any(v != 0.0 for v in lam0_read["dgrad"]):
        raise CheckError("lambda_zero: dgrad 非全 0")
    if abs(lam0_read["loss"] - lam0_read["sumSq"] / lam0_read["normalizer"]) > 1e-7:
        raise CheckError("lambda_zero: loss ≠ 空间 L2")

    # 6) 全 invalid velocity（.z=0）→ N_valid=0、dgrad 全 0、loss 退化空间。
    inv_ds = OUT / "dataset_all_invalid"
    inv_vel = base.make_velocity(WIDTH, HEIGHT, lambda x, y: (2.0, -1.0, 0.0))
    base.write_dataset(inv_ds, gt0, gt1, inv_vel)
    inv_read = do_run("all_invalid", inv_ds, DEFAULT_LAMBDA, vel_w=WIDTH, vel_h=HEIGHT)
    if summaries["all_invalid"]["n_valid"] != 0:
        raise CheckError("all_invalid: N_valid ≠ 0")
    if any(v != 0.0 for v in inv_read["dgrad"]):
        raise CheckError("all_invalid: dgrad 非全 0")
    if abs(inv_read["loss"] - inv_read["sumSq"] / inv_read["normalizer"]) > 1e-7:
        raise CheckError("all_invalid: loss 含时域项")

    # 7) render_scale=0.75：velocity 240×135 映射/缩放到输出 320×180 网格。
    RW, RH = 240, 135
    r075_ds = OUT / "dataset_r075"
    r075_vel = base.make_velocity(
        RW, RH, lambda x, y: (1.25, 0.75, 0.0 if (x + y) % 7 == 0 else 1.0))
    base.write_dataset(r075_ds, gt0, gt1, r075_vel, ow=WIDTH, oh=HEIGHT,
                       vel_w=RW, vel_h=RH)
    do_run("render075", r075_ds, DEFAULT_LAMBDA, render_scale=0.75,
           vel_w=RW, vel_h=RH)
    if not (0 < summaries["render075"]["n_valid"] < WIDTH * HEIGHT):
        raise CheckError("render075: N_valid 不在 (0,W*H)")

    # 8) 两跑逐位一致（fractional 同配置独立进程，SHA 含 dgrad）。
    dup_ds = OUT / "dataset_fractional_dup"
    base.write_dataset(dup_ds, gt0, gt1, frac_vel)
    do_run("fractional_dup", dup_ds, DEFAULT_LAMBDA, vel_w=WIDTH, vel_h=HEIGHT)
    det = all(runs["fractional"]["shas"][k] == runs["fractional_dup"]["shas"][k]
              for k in READBACK_ATTACHMENTS)
    if not det:
        bad = [k for k in READBACK_ATTACHMENTS
               if runs["fractional"]["shas"][k] != runs["fractional_dup"]["shas"][k]]
        raise CheckError(f"两跑非确定（逐位不同附件: {bad}）")

    # 新 pass 不改变 K=1 loss/dparams：所有场景 dloss 已对 CPU 镜像一致；dparams 有限；
    # λ=0→0.05→全 invalid 下 dparams 由既有 K=1 loss 决定（与 CPU 镜像一致即证没混入 dgrad）。
    for tag, rd in readings.items():
        if not all(math.isfinite(v) for v in rd["dparams"]):
            raise CheckError(f"{tag}: training_dparams_readout 含非有限值")

    result = {
        "width": WIDTH, "height": HEIGHT, "defaultLambda": DEFAULT_LAMBDA,
        "adjointTolerance": {"abs": ADJOINT_ABS_TOL, "rel": ADJOINT_REL_TOL},
        "scenarios": summaries,
        "determinism": {"bitwise_sha_equal": det,
                        "shas": {tag: runs[tag]["shas"] for tag in runs}},
        "k1Unchanged": {
            "note": "每场景 dloss/loss_readout 与 CPU 镜像一致；dgrad 无 K=1 消费者"
                    "（图事实由 test_training_graph 反锚）；training_temporal_invariance "
                    "由 training_temporal_loss_check.py 重跑另证",
            "losses": {tag: readings[tag]["loss"] for tag in readings},
            "dparams": {tag: readings[tag]["dparams"] for tag in readings},
        },
    }
    (OUT / "readings.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"[training_temporal_warp_adjoint_check] 两跑 SHA 逐位一致={det}；"
          f"读数 → {OUT / 'readings.json'}")
    print("[training_temporal_warp_adjoint_check] PASS")
    return 0


# ══════════════════════════════════════════════════════════════ 纯 CPU selftest
def selftest() -> int:
    checks = 0
    w, h = 8, 6
    n = w * h
    out = _lcg_pixels(w, h, 11)
    gt = _lcg_pixels(w, h, 23)
    prev_out = _lcg_pixels(w, h, 37)
    prev_gt = _lcg_pixels(w, h, 53)
    delta_prev = _delta_field(w, h, 71)
    lam = 0.05

    def expect_pass(tag: str, ref: dict, cand: list[float]):
        nonlocal checks
        errs, _ = compare_adjoint(ref["dprev"], cand, 1e-16, 1e-14)
        if errs:
            raise CheckError(f"selftest 阳性 '{tag}' 被判红: {errs[:2]}")
        checks += 1

    def expect_red(tag: str, ref: dict, cand: list[float]):
        nonlocal checks
        errs, _ = compare_adjoint(ref["dprev"], cand, 1e-16, 1e-14)
        if not errs:
            raise CheckError(f"selftest 反锚 '{tag}' 没被判红")
        checks += 1

    def fd_check(tag: str, out_, gt_, po_, pg_, vel_, ow_, oh_, vw_, vh_, lam_,
                 active=True, vel_scale=None):
        nonlocal checks
        ref = reference_prev_out_adjoint(out_, gt_, po_, pg_, vel_, ow_, oh_, vw_, vh_,
                                         lam_, active=active, vel_scale=vel_scale)
        dot = _dot_ignoring_alpha(ref["dprev"], delta_prev[:len(ref["dprev"])])
        fd = _directional_fd(out_, gt_, po_, pg_, vel_, ow_, oh_, vw_, vh_, lam_,
                             delta_prev[:len(po_)], active=active, vel_scale=vel_scale)
        if abs(dot) < 1e-10:
            raise CheckError(f"selftest FD '{tag}' 方向导数过小（{dot!r}，无分辨力）")
        if abs(fd - dot) > 1e-8 + 1e-4 * abs(dot):
            raise CheckError(f"selftest FD '{tag}' 不符: FD={fd!r} 解析={dot!r}")
        checks += 1

    zero_vel = base.make_velocity(w, h, lambda x, y: (0.0, 0.0, 1.0))
    frac_vel = base.make_velocity(w, h, lambda x, y: (1.5, 0.5, 1.0))
    part_vel = base.make_velocity(
        w, h, lambda x, y: (1.5, 0.5, 0.0 if (x + 2 * y) % 5 == 0 else 1.0))
    int_vel = base.make_velocity(w, h, lambda x, y: (2.0, -1.0, 1.0))
    far_vel = base.make_velocity(w, h, lambda x, y: (-6.0, 0.0, 1.0))
    inv_vel = base.make_velocity(w, h, lambda x, y: (1.5, 0.5, 0.0))
    edge_vel = base.make_velocity(w, h, lambda x, y: (0.0, 0.0, 1.0))

    # 1) identity（Δp=Δg=0）→ 全 0
    r_id = reference_prev_out_adjoint(out, out, out, out, zero_vel, w, h, w, h, lam)
    if any(v != 0.0 for v in r_id["dprev"]):
        raise CheckError("selftest identity dprev 非 0")
    expect_pass("identity_zero", r_id, r_id["dprev"])

    # 2) 整数平移 / 分数平移 / 部分 invalid / 大位移出帧 / 全 invalid / clamp 边界
    for tag, vel_ in (("integer_shift", int_vel), ("fractional_shift", frac_vel),
                      ("partial_invalid", part_vel), ("large_out_of_frame", far_vel),
                      ("all_invalid", inv_vel), ("clamp_boundary", edge_vel)):
        ref = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, vel_, w, h, w, h, lam)
        expect_pass(tag, ref, ref["dprev"])
        if tag != "all_invalid":
            fd_check(tag + "_fd", out, gt, prev_out, prev_gt, vel_, w, h, w, h, lam)
    fd_inv = _directional_fd(out, gt, prev_out, prev_gt, inv_vel, w, h, w, h, lam,
                             delta_prev)
    if abs(fd_inv) > 1e-12:
        raise CheckError(f"selftest all_invalid FD={fd_inv!r} ≠ 0")
    checks += 1
    r_frac = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, frac_vel, w, h, w, h, lam)
    r_part = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, part_vel, w, h, w, h, lam)
    r_int = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, int_vel, w, h, w, h, lam)
    r_far = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, far_vel, w, h, w, h, lam)
    r_inv = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, inv_vel, w, h, w, h, lam)
    if r_inv["n_valid"] != 0 or any(v != 0.0 for v in r_inv["dprev"]):
        raise CheckError("selftest all_invalid dprev 非 0")
    if not (0 < r_part["n_valid"] < n):
        raise CheckError("selftest partial_invalid N_valid 不在 (0,n)")
    if r_far["n_valid"] == n or r_far["n_valid"] == 0:
        raise CheckError("selftest large_out_of_frame 出帧未排除/全空")

    # 3) render_scale 缩放（输出 8×6，velocity 4×3）+ 缩放错反锚
    vw2, vh2 = 4, 3
    vel2 = base.make_velocity(vw2, vh2, lambda x, y: (1.0, 0.5, 1.0))
    r_scale = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, vel2, w, h,
                                         vw2, vh2, lam)
    expect_pass("velocity_scaling", r_scale, r_scale["dprev"])
    fd_check("velocity_scaling_fd", out, gt, prev_out, prev_gt, vel2, w, h, vw2, vh2, lam)
    r_unscaled = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, vel2, w, h,
                                            vw2, vh2, lam, vel_scale=(1.0, 1.0))
    if r_unscaled["dprev"] == r_scale["dprev"]:
        raise CheckError("selftest 缩放变异无分辨力")
    expect_red("velocity_scaling_mutant", r_scale, r_unscaled["dprev"])

    # 4) 反锚：漏负号（用 + 号，等价于把 dL/dout 的符号冒充 prev-out 梯度）
    expect_red("missing_minus_sign", r_frac, [-v for v in r_frac["dprev"]])
    # 反锚：漏 valid（把部分 invalid 场景当全有效）
    r_part_noval = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, frac_vel,
                                              w, h, w, h, lam)
    expect_red("missing_valid_mask", r_part, r_part_noval["dprev"])
    # 反锚：速度符号反（用 cur−prev 的场）
    rev_vel = base.make_velocity(w, h, lambda x, y: (-1.5, -0.5, 1.0))
    r_rev = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, rev_vel,
                                       w, h, w, h, lam)
    expect_red("velocity_sign_reversed", r_frac, r_rev["dprev"])
    # 反锚：分母错（3·W·H 而非 3·N_valid；partial 场景可分辨）
    r_denom = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, part_vel,
                                         w, h, w, h, lam)
    scale_ratio = n / float(r_part["n_valid"])
    expect_red("wrong_denominator", r_part, [v * scale_ratio for v in r_denom["dprev"]])
    # 反锚：λ 守卫漏（λ=0 / temporalActive=0 / 全 invalid 仍非 0）
    r_lam0 = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, frac_vel,
                                        w, h, w, h, 0.0)
    if any(v != 0.0 for v in r_lam0["dprev"]):
        raise CheckError("selftest λ=0 参考非 0")
    expect_red("lambda_zero_leak", r_lam0, r_frac["dprev"])
    r_inactive = reference_prev_out_adjoint(out, gt, prev_out, prev_gt, frac_vel,
                                            w, h, w, h, lam, active=False)
    expect_red("inactive_leak", r_inactive, r_frac["dprev"])
    expect_red("all_invalid_leak", r_inv, r_frac["dprev"])
    # 反锚：forward-warp 冒充转置（dprev[p] = g[p]，不散射/不加权）
    g_at_q = [0.0] * (n * 4)
    for idx, d in enumerate(r_frac["diffs"]):
        if d is None:
            continue
        b = idx * 4
        for c in range(3):
            g_at_q[b + c] = base.ref_sign(d[c]) * (-lam / (3.0 * r_frac["n_valid"]))
    expect_red("forward_warp_impersonation", r_frac, g_at_q)
    # 反锚：重叠/clamp 合并丢项（last-write-wins：覆盖而不是累加）——分数平移下同 p 收到
    # 4 个 q 的贡献，覆盖会丢
    last_write = [0.0] * (n * 4)
    scale = -lam / (3.0 * r_frac["n_valid"])
    for idx, d in enumerate(r_frac["diffs"]):
        if d is None:
            continue
        x = idx % w
        y = idx // w
        valid, vx, vy = base.sample_velocity(frac_vel, w, h, x, y, w, h)
        if not valid or x + vx < 0 or x + vx > w - 1 or y + vy < 0 or y + vy > h - 1:
            continue
        tap = base.bilinear_tap(x + vx, y + vy, w, h)
        x0, y0, x1, y1, w00, w10, w01, w11 = tap
        for (px, py, ww) in ((x0, y0, w00), (x1, y0, w10),
                             (x0, y1, w01), (x1, y1, w11)):
            if ww == 0.0:
                continue
            b = (py * w + px) * 4
            for c in range(3):
                last_write[b + c] = ww * base.ref_sign(d[c]) * scale
    expect_red("missing_overlap_merge", r_frac, last_write)

    # 5) 定向有限差分（多场景多样本）
    fd_check("fd_fractional", out, gt, prev_out, prev_gt, frac_vel, w, h, w, h, lam)
    fd_check("fd_partial", out, gt, prev_out, prev_gt, part_vel, w, h, w, h, lam)
    fd_check("fd_integer", out, gt, prev_out, prev_gt, int_vel, w, h, w, h, lam)
    fd_check("fd_lam_scaled", out, gt, prev_out, prev_gt, frac_vel, w, h, w, h, 0.1)

    print(f"[training_temporal_warp_adjoint_check] selftest PASS（阳性/反锚/FD {checks} 项）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    try:
        if args.selftest:
            return selftest()
        return real_run()
    except (CheckError, OSError) as exc:
        print(f"[training_temporal_warp_adjoint_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
