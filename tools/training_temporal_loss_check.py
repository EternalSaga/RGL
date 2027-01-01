#!/usr/bin/env python3
"""training_temporal_loss_check —— 阶段 4 切片 2 dev-only 正式 loss（l2_temporal）真 GPU 夹具
（stdlib-only）。

口径（判据本体在引擎图内；本脚本只编排 + CPU 镜像对拍）：
  1. 合成 `gt-dynamic-seq-v1` 小数据集（输出 320x180 rgba32 GT；LR 输入四件套
     color/scene_hdr/depth/velocity，velocity 按 `render_scale` 决定的 render 网格）；
  2. staging 配置（`aa=fsr` + `fsr temporal/jitter=false` + `rtgi` 收敛门关（让静态帧
     逐帧逐位相同）+ `subsystems.lua` 声明 `training` + `training.lua`
     `loss="l2_temporal"`, `frame_index>=1`）；
  3. CPU 镜像公式（与 shader 头注单源同式）：
       Δp = out_t − warp(prev_out), Δg = gt_t − warp(prev_gt)
       L = Σ(out−gt)²/(3WH) + λ_T · Σ_valid,c |Δp−Δg| / (3·N_valid)
       dL/dout_t = 2(out−gt)/(3WH) + λ_T·valid·sign(Δp−Δg)/(3·N_valid)（K=1 prev-out detach）
     velocity 采样/双线性 warp 与 `tools/imgqa/seq_metrics.cpp` 同口径：中心映射到 velocity
     网格、`.xy` 双线性、最近邻 `.z>=0.5`、`.xy` 乘 outRes/velRes、上一帧点 = 当前 + v、
     出帧/无效像素不进时域项与分母；首帧 `temporalActive=0` 项=0/梯度=0；
  4. 真 GPU 锚点（每次独立进程；读数落 `build/training_fixture_temporal/`）：
     · identity：两帧 GT 相同 + velocity 0（静态帧 out_t == prev_out bitwise）⟹ 时域项 0、
       loss == 空间 L2（dL 无时域分量）；
     · frozen history：GT 变、pred 不变（静态）⟹ 时域项 >0、loss/dL 与 CPU 镜像一致；
     · wrong frame：prev GT 换成另一帧 ⟹ 时域项变化；用当前 GT 当 prev 的 CPU 镜像必红；
     · λ_T 缩放/退化：λ=0 / 0.05 / 0.1 三档：loss 差值线性、λ=0 退化为空间 L2；
     · 全 invalid velocity（.z=0）⟹ N_valid=0、时域 0、loss/dL 只剩空间项；
     · 运动场：整数平移 vx=2（出帧像素被排除、N_valid=W*H−2H）、fractional (1.5,0.5) +
       部分 .z 无效（双线性 warp + 最近邻有效位 + 有效像素分母）、render_scale=0.75
       （velocity 240×135 映射/缩放，输出仍 320×180）；
     · raw FD / 梯度入 dParams：loss 对 λ 的中心/前向差分 vs 解析时域均值；dParams 对 λ
       线性（证明时域梯度确实进入 dloss→adjoint→dParams，而非只有数值项）；逐像素 dloss
       vs CPU 镜像（sign/分母/valid 掩膜/warp）；
     · 两跑逐位一致（同配置独立进程全部回读附件 SHA256 相同）。

`--selftest`（纯 CPU，毫秒级）：CPU 镜像阳性 + 反锚（identity、冻结历史、错帧、λ=0、
全 invalid、velocity 缩放、首帧跳过，以及漏 sign/分母错/漏 detach/漏时域/缩放错 变异必红）。

退出码：0 = 全部通过；1 = 前置/采集/数值/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD_KDX = ROOT / "build" / "kdx"
EXE = BUILD_KDX / "kdx"
OUT = ROOT / "build" / "training_fixture_temporal"
STAGING = BUILD_KDX / ".training_temporal_staging"
WIDTH, HEIGHT = 320, 180
DEFAULT_LAMBDA = 0.05
READBACK_ATTACHMENTS = ["upscale_out", "training_gt", "training_dloss",
                        "training_loss_readout", "training_dparams_readout",
                        "training_prev_out", "training_prev_gt", "training_velocity"]
EXPECTED_TEMPORAL_PASSES = [
    "training_gt_upload", "training_prev_gt_upload", "training_velocity_upload",
    "training_loss", "training_loss_reduce", "training_temporal_dloss",
    "training_rcas_adjoint", "training_accum_adjoint", "training_accum_lr_adjoint",
    "training_instability_adjoint", "training_reactivity_adjoint",
    "training_dparams_reduce", "training_prev_out_commit"]
EXPECTED_TEMPORAL_ATTACHMENTS = [
    "training_gt", "training_dloss", "training_loss_partial", "training_loss_readout",
    "training_rcas_dinput", "training_dparams_partial", "training_accum_partial",
    "training_accum_dmask_local", "training_accum_dluma_local", "training_accum_dmask",
    "training_accum_dluma", "training_reactivity_partial", "training_instability_dmask",
    "training_dparams_readout", "training_prev_out", "training_prev_gt",
    "training_velocity", "training_temporal_diff", "training_gt_buffer",
    "training_loss_scalar", "training_dparams", "training_prev_gt_buffer",
    "training_velocity_buffer"]

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402


class CheckError(RuntimeError):
    pass


# ══════════════════════════════════════════════════════════════════ CPU 镜像
# 口径单源 = kdx/shaders/training_math_temporal.slang + tools/imgqa/seq_metrics.cpp。
def bilinear_tap(sx: float, sy: float, w: int, h: int):
    x0 = int(math.floor(sx))
    y0 = int(math.floor(sy))
    wx = sx - x0
    wy = sy - y0
    x1 = min(x0 + 1, w - 1)
    y1 = min(y0 + 1, h - 1)
    return (x0, y0, x1, y1,
            (1.0 - wx) * (1.0 - wy), wx * (1.0 - wy),
            (1.0 - wx) * wy, wx * wy)


def sample_bilinear(img: list[float], w: int, h: int, tap) -> tuple[float, float, float]:
    x0, y0, x1, y1, w00, w10, w01, w11 = tap
    i00 = (y0 * w + x0) * 4
    i10 = (y0 * w + x1) * 4
    i01 = (y1 * w + x0) * 4
    i11 = (y1 * w + x1) * 4
    return tuple(
        w00 * img[i00 + c] + w10 * img[i10 + c]
        + w01 * img[i01 + c] + w11 * img[i11 + c]
        for c in range(3))


def sample_velocity(vel: list[float], vw: int, vh: int, x: int, y: int,
                    ow: int, oh: int, vel_scale=None):
    """返回 (valid, vx_out_px, vy_out_px)；口径 = seq_metrics::sampleVelocity。"""
    u = (x + 0.5) * float(vw) / ow - 0.5
    v = (y + 0.5) * float(vh) / oh - 0.5
    cu = min(max(u, 0.0), float(vw) - 1.0)
    cv = min(max(v, 0.0), float(vh) - 1.0)
    tap = bilinear_tap(cu, cv, vw, vh)
    x0, y0, x1, y1, w00, w10, w01, w11 = tap
    nx = min(max(int(math.floor(cu + 0.5)), 0), vw - 1)
    ny = min(max(int(math.floor(cv + 0.5)), 0), vh - 1)
    z = vel[(ny * vw + nx) * 4 + 2]
    vx = (w00 * vel[(y0 * vw + x0) * 4] + w10 * vel[(y0 * vw + x1) * 4]
          + w01 * vel[(y1 * vw + x0) * 4] + w11 * vel[(y1 * vw + x1) * 4])
    vy = (w00 * vel[(y0 * vw + x0) * 4 + 1] + w10 * vel[(y0 * vw + x1) * 4 + 1]
          + w01 * vel[(y1 * vw + x0) * 4 + 1] + w11 * vel[(y1 * vw + x1) * 4 + 1])
    scale_x = ow / float(vw) if vel_scale is None else vel_scale[0]
    scale_y = oh / float(vh) if vel_scale is None else vel_scale[1]
    return (z >= 0.5), vx * scale_x, vy * scale_y


def ref_sign(x: float) -> float:
    return 1.0 if x > 0.0 else (-1.0 if x < 0.0 else 0.0)


def reference_temporal(out: list[float], gt: list[float], prev_out: list[float],
                       prev_gt: list[float], vel: list[float], ow: int, oh: int,
                       vw: int, vh: int, lam: float, active: bool = True,
                       vel_scale=None) -> dict:
    """CPU 镜像：返回 spatial/sumSq/normalizer/temporal_sum/mean/n_valid/loss/
    n_valid_readout/dloss（rgba flat）/diffs（每像素 None 或 (dr,dg,db)）。"""
    n = ow * oh
    normalizer = 3.0 * ow * oh
    spatial_sum = 0.0
    dloss = [0.0] * (n * 4)
    inv_norm = 1.0 / normalizer
    for y in range(oh):
        for x in range(ow):
            base = (y * ow + x) * 4
            for c in range(3):
                d = out[base + c] - gt[base + c]
                spatial_sum += d * d
                dloss[base + c] = 2.0 * inv_norm * d
    spatial = spatial_sum / normalizer
    temporal_sum = 0.0
    diffs = [None] * n
    n_valid = 0
    if active:
        for y in range(oh):
            for x in range(ow):
                valid, vx, vy = sample_velocity(vel, vw, vh, x, y, ow, oh, vel_scale)
                if not valid:
                    continue
                sx = x + vx
                sy = y + vy
                if sx < 0.0 or sx > ow - 1 or sy < 0.0 or sy > oh - 1:
                    continue
                tap = bilinear_tap(sx, sy, ow, oh)
                po = sample_bilinear(prev_out, ow, oh, tap)
                pg = sample_bilinear(prev_gt, ow, oh, tap)
                base = (y * ow + x) * 4
                d = tuple((out[base + c] - po[c]) - (gt[base + c] - pg[c])
                          for c in range(3))
                diffs[y * ow + x] = d
                temporal_sum += abs(d[0]) + abs(d[1]) + abs(d[2])
                n_valid += 1
    temporal_mean = temporal_sum / (3.0 * n_valid) if active and n_valid > 0 else 0.0
    loss = spatial + lam * temporal_mean if active and n_valid > 0 else spatial
    n_readout = float(n_valid) if active and n_valid > 0 else 0.0
    if active and n_valid > 0 and lam != 0.0:
        scale = lam / (3.0 * n_valid)
        for idx, d in enumerate(diffs):
            if d is None:
                continue
            base = idx * 4
            for c in range(3):
                dloss[base + c] += ref_sign(d[c]) * scale
    return {"spatial": spatial, "spatial_sum": spatial_sum, "normalizer": normalizer,
            "temporal_sum": temporal_sum, "temporal_mean": temporal_mean,
            "n_valid": float(n_valid), "loss": loss, "n_readout": n_readout,
            "dloss": dloss, "diffs": diffs}


def compare_reading(ref: dict, gpu: dict, rel_tol: float = 2e-4,
                    abs_tol: float = 1e-7, diff_guard: float = 1e-3,
                    dloss_rel: float = 5e-4, dloss_abs: float = 2e-6,
                    require_nvalid: bool = True) -> tuple[list[str], dict]:
    """把 CPU 镜像与 GPU 读数（loss/sumSq/normalizer/n_valid/dloss）逐项对拍。"""
    errors: list[str] = []
    loss = float(gpu["loss"])
    if not (math.isfinite(loss) and math.isfinite(gpu["sumSq"])
            and math.isfinite(gpu["normalizer"]) and math.isfinite(gpu["n_valid"])):
        errors.append("GPU loss 读回非有限")
    if abs(gpu["normalizer"] - ref["normalizer"]) > 1e-3:
        errors.append(f"normalizer {gpu['normalizer']} ≠ 3WH {ref['normalizer']}")
    diff_sq = abs(gpu["sumSq"] - ref["spatial_sum"])
    if diff_sq > abs_tol + rel_tol * max(abs(ref["spatial_sum"]), 1.0):
        errors.append(f"spatialSumSq 不符: gpu={gpu['sumSq']!r} cpu={ref['spatial_sum']!r}")
    if require_nvalid:
        if abs(float(gpu["n_valid"]) - ref["n_readout"]) > 0.5:
            errors.append(f"N_valid 不符: gpu={gpu['n_valid']!r} cpu={ref['n_readout']!r}")
    loss_diff = abs(loss - ref["loss"])
    if loss_diff > abs_tol + rel_tol * abs(ref["loss"]):
        errors.append(f"loss 不符: gpu={loss!r} cpu={ref['loss']!r} diff={loss_diff!r}")
    exp_dloss = ref["dloss"]
    got_dloss = gpu["dloss"]
    if len(got_dloss) != len(exp_dloss):
        return errors + [f"dloss 元素数 {len(got_dloss)} ≠ {len(exp_dloss)}"], {}
    max_abs = 0.0
    bad = 0
    n = len(exp_dloss) // 4
    temporal_scale = (ref["temporal_sum"] / max(1.0, ref["n_valid"])) if ref["n_valid"] > 0 else 0.0
    for i in range(n):
        base = i * 4
        d = ref["diffs"][i]
        for c in range(3):
            got = got_dloss[base + c]
            exp = exp_dloss[base + c]
            delta = abs(got - exp)
            max_abs = max(max_abs, delta)
            if d is not None and abs(d[c]) < diff_guard:
                # sign 折点近零：符号翻转是次梯度选择差，只要求偏差有界。
                bound = dloss_abs + dloss_rel * max(abs(exp), temporal_scale, 1e-6)
                if delta > bound:
                    bad += 1
            elif delta > dloss_abs + dloss_rel * max(abs(exp), 1e-9):
                bad += 1
        if abs(got_dloss[base + 3]) > max(dloss_abs, 1e-6):
            bad += 1
    if bad:
        errors.append(f"dL/dout 有 {bad} 个分量超出容差（max_abs={max_abs!r}）")
    summary = {"cpu_spatial": ref["spatial"], "cpu_temporal_mean": ref["temporal_mean"],
               "cpu_temporal_sum": ref["temporal_sum"], "cpu_n_valid": ref["n_valid"],
               "cpu_loss": ref["loss"], "gpu_loss": loss, "loss_abs_diff": loss_diff,
               "spatial_sum_abs_diff": diff_sq, "gpu_n_valid": gpu["n_valid"],
               "dloss_max_abs_diff": max_abs, "dloss_bad_components": bad}
    return errors, summary


# ══════════════════════════════════════════════════════════════════ 数据合成
def pack_raw(width: int, height: int, format_tag: str, payload: bytes) -> bytes:
    tag = format_tag.encode("ascii")
    if len(tag) >= 24:
        raise CheckError(f"format tag too long: {format_tag!r}")
    bpp = {"rgba32_sfloat": 16, "rgba16_sfloat": 8, "d32_sfloat": 4}[format_tag]
    header = struct.pack("<8sIIII24sQQ", b"KDXRAW01", width, height, bpp, len(tag),
                         tag + b"\0" * (24 - len(tag)), len(payload), 0)
    return header + payload


def parse_raw(path: Path):
    data = path.read_bytes()
    if len(data) < 64:
        raise CheckError(f"{path}: 小于 64B 容器头")
    magic, w, h, bpp, tag_len, tag_raw, payload_bytes, reserved = struct.unpack_from(
        "<8sIIII24sQQ", data, 0)
    if magic != b"KDXRAW01":
        raise CheckError(f"{path}: magic 非法")
    tag = tag_raw[:tag_len].decode("ascii", "replace")
    if reserved != 0 or payload_bytes != w * h * bpp or len(data) - 64 != payload_bytes:
        raise CheckError(f"{path}: 头字段不自洽")
    return ({"width": w, "height": h, "bytesPerPixel": bpp, "format": tag,
             "payloadBytes": payload_bytes}, data[64:])


def decode_f32(payload: bytes) -> list[float]:
    if len(payload) % 4 != 0:
        raise CheckError("f32 payload 不是 4B 对齐")
    return list(struct.unpack(f"<{len(payload) // 4}f", payload))


def decode_f16(payload: bytes) -> list[float]:
    if len(payload) % 2 != 0:
        raise CheckError("f16 payload 不是 2B 对齐")
    return list(struct.unpack(f"<{len(payload) // 2}e", payload))


def make_gt_pixels(w: int, h: int, shift=(0.0, 0.0, 0.0)) -> list[float]:
    vals: list[float] = []
    for y in range(h):
        for x in range(w):
            r = (x + 0.5) / float(w) + shift[0]
            g = (y + 0.5) / float(h) + shift[1]
            b = 0.2 + 0.3 * float((x * 7 + y * 13) % 17) / 17.0 + shift[2]
            vals.extend((r, g, b, 1.0))
    return vals


def make_velocity(vw: int, vh: int, field) -> list[float]:
    """field(x, y) -> (vx, vy, z)；全部量都用 half 可精确表示的值。"""
    vals: list[float] = []
    for y in range(vh):
        for x in range(vw):
            vx, vy, z = field(x, y)
            vals.extend((vx, vy, z, 0.0))
    return vals


def write_frame(root: Path, idx: int, gt: list[float], vel: list[float],
                ow: int, oh: int, vw: int, vh: int) -> dict:
    frame_dir = root / "frames" / f"{idx:04d}"
    in_dir = frame_dir / "inputs"
    gt_dir = frame_dir / "gt"
    in_dir.mkdir(parents=True, exist_ok=True)
    gt_dir.mkdir(parents=True, exist_ok=True)
    gt_file = f"frames/{idx:04d}/gt/gt_scene_hdr.bin"
    (root / gt_file).write_bytes(
        pack_raw(ow, oh, "rgba32_sfloat", struct.pack(f"<{len(gt)}f", *gt)))
    inputs = {}
    for name in ("color", "scene_hdr"):
        px = [0.0] * (vw * vh * 4)
        rel = f"frames/{idx:04d}/inputs/{name}.bin"
        (root / rel).write_bytes(
            pack_raw(vw, vh, "rgba16_sfloat", struct.pack(f"<{len(px)}e", *px)))
        inputs[name] = {"file": rel, "format": "rgba16_sfloat", "width": vw, "height": vh}
    depth = [0.5] * (vw * vh)
    rel = f"frames/{idx:04d}/inputs/depth.bin"
    (root / rel).write_bytes(
        pack_raw(vw, vh, "d32_sfloat", struct.pack(f"<{len(depth)}f", *depth)))
    inputs["depth"] = {"file": rel, "format": "d32_sfloat", "width": vw, "height": vh}
    rel = f"frames/{idx:04d}/inputs/velocity.bin"
    (root / rel).write_bytes(
        pack_raw(vw, vh, "rgba16_sfloat", struct.pack(f"<{len(vel)}e", *vel)))
    inputs["velocity"] = {"file": rel, "format": "rgba16_sfloat", "width": vw,
                          "height": vh}
    return {"idx": idx, "inputs": inputs,
            "gt": {"file": gt_file, "format": "rgba32_sfloat", "width": ow,
                   "height": oh}}


def write_dataset(root: Path, gt0: list[float], gt1: list[float], vel1: list[float],
                  vel0: list[float] | None = None, ow: int = WIDTH, oh: int = HEIGHT,
                  vel_w: int | None = None, vel_h: int | None = None) -> None:
    if vel_w is None:
        vel_w = ow
    if vel_h is None:
        vel_h = oh
    if vel0 is None:
        vel0 = vel1
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    frames = [write_frame(root, 0, gt0, vel0, ow, oh, vel_w, vel_h),
              write_frame(root, 1, gt1, vel1, ow, oh, vel_w, vel_h)]
    manifest = {"schema": "gt-dynamic-seq-v1", "frames": frames}
    (root / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")


# ══════════════════════════════════════════════════════════════════ 引擎编排
def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def stage_training_configs(dataset: Path, port: int, loss: str, temporal_weight: float | None,
                           frame_index: int = 1, render_scale: float | None = None) -> None:
    smoke.STAGING = STAGING
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=render_scale,
                        aa="fsr", fsr_temporal=False, fsr_jitter=False, rpc_port=port)
    # 收敛门关：静态场景下各引擎帧 upscale_out 逐位相同（时域 loss 的 prev-out 可确定对照）。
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


def run_once(tag: str, port: int, log_path: Path, out_dir: Path,
             expect_temporal: bool = True) -> dict:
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
                              {"dir": str(out_dir), "prefix": "tt_",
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
    if expect_temporal:
        for want in EXPECTED_TEMPORAL_PASSES:
            if want not in pass_names:
                raise CheckError(f"{tag}: /state 图里缺时域 pass '{want}'")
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
        meta, payload = parse_raw(run["by_name"][name])
        return meta, payload
    out_meta, out_pay = parse("upscale_out")
    gt_meta, gt_pay = parse("training_gt")
    dloss_meta, dloss_pay = parse("training_dloss")
    ro_meta, ro_pay = parse("training_loss_readout")
    dp_meta, dp_pay = parse("training_dparams_readout")
    po_meta, po_pay = parse("training_prev_out")
    pg_meta, pg_pay = parse("training_prev_gt")
    vel_meta, vel_pay = parse("training_velocity")
    if (out_meta["width"], out_meta["height"]) != (ow, oh):
        raise CheckError(f"upscale_out 尺寸 {out_meta['width']}x{out_meta['height']} 不符")
    if (dloss_meta["width"], dloss_meta["height"]) != (ow, oh):
        raise CheckError("training_dloss 尺寸不符")
    if (po_meta["width"], po_meta["height"]) != (ow, oh):
        raise CheckError("training_prev_out 尺寸不符")
    if (pg_meta["width"], pg_meta["height"]) != (ow, oh):
        raise CheckError("training_prev_gt 尺寸不符")
    if (ro_meta["width"], ro_meta["height"]) != (1, 1):
        raise CheckError("training_loss_readout 不是 1x1")
    if (dp_meta["width"], dp_meta["height"]) != (3, 1):
        raise CheckError("training_dparams_readout 不是 3x1")
    out = decode_f16(out_pay)
    gt = decode_f32(gt_pay)
    if len(gt) != ow * oh * 4:
        raise CheckError("training_gt 元素数不符")
    dloss = decode_f32(dloss_pay)
    readout = decode_f32(ro_pay)
    dp = decode_f32(dp_pay)
    prev_out = decode_f16(po_pay)
    prev_gt = decode_f32(pg_pay)
    vel = decode_f32(vel_pay)
    if len(readout) != 4 or len(dp) != 12:
        raise CheckError("readout payload 元素数不符（loss=4 / dparams=12）")
    if vel_meta["format"] != "rgba32_sfloat":
        raise CheckError("training_velocity 格式不是 rgba32_sfloat")
    return {"out": out, "gt": gt, "dloss": dloss, "prev_out": prev_out,
            "prev_gt": prev_gt, "vel": vel, "vel_w": vel_meta["width"],
            "vel_h": vel_meta["height"], "loss": readout[0], "sumSq": readout[1],
            "normalizer": readout[2], "n_valid": readout[3], "dparams": dp,
            "sha": run["shas"]}


def gpu_view(reading: dict) -> dict:
    return {"loss": reading["loss"], "sumSq": reading["sumSq"],
            "normalizer": reading["normalizer"], "n_valid": reading["n_valid"],
            "dloss": reading["dloss"]}


def half_round(values: list[float]) -> list[float]:
    """模拟数据集 rgba16_sfloat 落盘再解码（上传回读应等于 half→float 精确值）。"""
    return list(struct.unpack(f"<{len(values)}e", struct.pack(f"<{len(values)}e", *values)))


def assert_uploads(tag: str, reading: dict, gt0: list[float], gt1: list[float],
                   vel1: list[float]) -> None:
    """回读的 prev_gt/gt/velocity 必须与数据集逐值一致（上传路径校验）。"""
    if max(abs(a - b) for a, b in zip(reading["prev_gt"], gt0)) > 1e-6:
        raise CheckError(f"{tag}: training_prev_gt 与数据集 frame0 不一致（帧错配或上传错）")
    if max(abs(a - b) for a, b in zip(reading["gt"], gt1)) > 1e-6:
        raise CheckError(f"{tag}: training_gt 与数据集 frame1 不一致")
    expected_vel = half_round(vel1)
    if len(reading["vel"]) != len(expected_vel):
        raise CheckError(f"{tag}: training_velocity 元素数不符")
    if max(abs(a - b) for a, b in zip(reading["vel"], expected_vel)) > 1e-6:
        raise CheckError(f"{tag}: training_velocity 与数据集不一致")


# ══════════════════════════════════════════════════════════════════ 真 GPU 夹具
def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    OUT.mkdir(parents=True, exist_ok=True)
    runs: dict[str, dict] = {}
    readings: dict[str, dict] = {}
    meta: dict[str, dict] = {}

    def do_run(tag: str, dataset: Path, lam: float | None, *, loss="l2_temporal",
               frame_index: int = 1, render_scale: float | None = None,
               ow: int = WIDTH, oh: int = HEIGHT, vel_w: int | None = None,
               vel_h: int | None = None, src_gt=None, src_vel=None) -> dict:
        port = smoke.pick_rpc_port()
        stage_training_configs(dataset, port, loss, lam, frame_index, render_scale)
        log_path = OUT / f"engine_{tag}.log"
        run = run_once(tag, port, log_path, OUT / tag, expect_temporal=(loss == "l2_temporal"))
        reading = read_reading(run, ow, oh)
        if vel_w is not None:
            if (reading["vel_w"], reading["vel_h"]) != (vel_w, vel_h):
                raise CheckError(f"{tag}: training_velocity 尺寸 "
                                 f"{reading['vel_w']}x{reading['vel_h']} ≠ {vel_w}x{vel_h}")
        if src_gt is not None:
            assert_uploads(tag, reading, src_gt[0], src_gt[1], src_vel)
        runs[tag] = run
        readings[tag] = reading
        print(f"[training_temporal_loss_check] {tag}: loss={reading['loss']:.9g} "
              f"spatial={reading['sumSq'] / reading['normalizer']:.9g} "
              f"N={reading['n_valid']:.0f} frame={run['frame']}")
        return reading

    base = make_gt_pixels(WIDTH, HEIGHT)
    delta = make_gt_pixels(WIDTH, HEIGHT, (0.35, -0.20, 0.10))
    zero_vel_valid = make_velocity(WIDTH, HEIGHT, lambda x, y: (0.0, 0.0, 1.0))

    # ── identity：两帧 GT 相同 + velocity 0（静态帧 out==prev_out）⟹ 时域 0 ──
    id_ds = OUT / "dataset_identity"
    write_dataset(id_ds, base, base, zero_vel_valid)
    id_read = do_run("identity", id_ds, DEFAULT_LAMBDA, src_gt=(base, base),
                     src_vel=zero_vel_valid)
    ref_id = reference_temporal(id_read["out"], id_read["gt"], id_read["prev_out"],
                                id_read["prev_gt"], id_read["vel"], WIDTH, HEIGHT,
                                id_read["vel_w"], id_read["vel_h"], DEFAULT_LAMBDA)
    if abs(ref_id["temporal_mean"]) > 1e-12:
        raise CheckError(f"identity: CPU 时域均值 {ref_id['temporal_mean']} 不为 0（静态帧 out≠prev_out？）")
    errs, sum_id = compare_reading(ref_id, gpu_view(id_read))
    if errs:
        raise CheckError("identity: " + "；".join(errs))
    if abs(id_read["loss"] - id_read["sumSq"] / id_read["normalizer"]) > 1e-7:
        raise CheckError("identity: 时域项非 0（loss ≠ 空间 L2）")

    # ── frozen history：GT 变、pred 不变（静态）⟹ 时域项 >0 ──
    frozen_ds = OUT / "dataset_frozen"
    write_dataset(frozen_ds, base, delta, zero_vel_valid)
    fr05 = do_run("frozen_lam05", frozen_ds, 0.05, src_gt=(base, delta),
                  src_vel=zero_vel_valid)
    fr00 = do_run("frozen_lam00", frozen_ds, 0.0, src_gt=(base, delta),
                  src_vel=zero_vel_valid)
    fr10 = do_run("frozen_lam10", frozen_ds, 0.10, src_gt=(base, delta),
                  src_vel=zero_vel_valid)
    refs = {}
    for tag, lam in (("frozen_lam05", 0.05), ("frozen_lam00", 0.0), ("frozen_lam10", 0.10)):
        rd = readings[tag]
        ref = reference_temporal(rd["out"], rd["gt"], rd["prev_out"], rd["prev_gt"],
                                 rd["vel"], WIDTH, HEIGHT, rd["vel_w"], rd["vel_h"], lam)
        refs[tag] = ref
        errs, summary = compare_reading(ref, gpu_view(rd))
        if errs:
            raise CheckError(f"{tag}: " + "；".join(errs))
        meta[tag] = summary
    if refs["frozen_lam05"]["temporal_mean"] <= 0.01:
        raise CheckError("frozen: 时域均值太小（夹具设计失效，锚点无分辨力）")
    # λ=0 退化：loss == spatial；dL 无时域分量
    if abs(fr00["loss"] - fr00["sumSq"] / fr00["normalizer"]) > 1e-7:
        raise CheckError("frozen λ=0: loss ≠ 空间 L2（λ_T 未生效）")

    # ── λ_T 缩放 + raw FD（loss 对 λ 差分 vs 解析时域均值）+ dParams 线性 ──
    sp = fr05["sumSq"] / fr05["normalizer"]
    tm = refs["frozen_lam05"]["temporal_mean"]
    for lam, rd in ((0.05, fr05), (0.10, fr10)):
        expected = sp + lam * tm
        if abs(rd["loss"] - expected) > 2e-6 + 2e-4 * abs(expected):
            raise CheckError(f"λ={lam}: loss={rd['loss']!r} ≠ spatial+λ·T={expected!r}")
        if abs(rd["n_valid"] - WIDTH * HEIGHT) > 0.5:
            raise CheckError(f"λ={lam}: N_valid={rd['n_valid']} ≠ W*H")
    fd_lam = (fr10["loss"] - fr00["loss"]) / 0.10
    fd_err = abs(fd_lam - tm)
    if fd_err > 1e-5 + 5e-4 * abs(tm):
        raise CheckError(f"raw FD wrt λ 不符: FD={fd_lam!r} 解析 temporalMean={tm!r} "
                         f"diff={fd_err!r}")
    # dParams 对 λ 线性（证明时域梯度进入 dParams，而非只有数值项）
    dp0, dp05, dp10 = fr00["dparams"], fr05["dparams"], fr10["dparams"]
    slope05 = [(dp05[i] - dp0[i]) / 0.05 for i in range(12)]
    slope10 = [(dp10[i] - dp0[i]) / 0.10 for i in range(12)]
    slope_bad = []
    for i in range(12):
        scale = max(abs(slope05[i]), abs(slope10[i]), 1e-9)
        if abs(slope05[i] - slope10[i]) > 2e-3 * scale + 2e-6:
            slope_bad.append((i, slope05[i], slope10[i]))
    if slope_bad:
        raise CheckError(f"dParams 对 λ 非线性（时域梯度未线性进入 dParams？）: {slope_bad[:3]}")
    if max(abs(v) for v in slope05) < 1e-6:
        raise CheckError(f"dParams 对 λ 斜率为 0（时域梯度没有进入 dParams）: {slope05}")
    if abs(dp05[5] - dp0[5]) < 1e-8:
        raise CheckError(f"sharpness 梯度未随 λ 变化: dp0[5]={dp0[5]} dp05[5]={dp05[5]}")

    # ── 全 invalid velocity：N_valid=0、时域 0 ──
    inv_ds = OUT / "dataset_invalid"
    inv_vel = make_velocity(WIDTH, HEIGHT, lambda x, y: (3.0, -2.0, 0.0))
    write_dataset(inv_ds, base, delta, inv_vel)
    inv_read = do_run("all_invalid", inv_ds, DEFAULT_LAMBDA, src_gt=(base, delta),
                      src_vel=inv_vel)
    ref_inv = reference_temporal(inv_read["out"], inv_read["gt"], inv_read["prev_out"],
                                 inv_read["prev_gt"], inv_read["vel"], WIDTH, HEIGHT,
                                 inv_read["vel_w"], inv_read["vel_h"], DEFAULT_LAMBDA)
    if ref_inv["n_valid"] != 0 or abs(ref_inv["temporal_mean"]) > 1e-12:
        raise CheckError("all_invalid: CPU N_valid/时域项不为 0（夹具设计失效）")
    if abs(inv_read["n_valid"]) > 0.5:
        raise CheckError(f"all_invalid: GPU N_valid={inv_read['n_valid']} ≠ 0")
    if abs(inv_read["loss"] - inv_read["sumSq"] / inv_read["normalizer"]) > 1e-7:
        raise CheckError("all_invalid: loss 含时域项（N_valid=0 时应只剩空间项）")
    errs, meta_inv = compare_reading(ref_inv, gpu_view(inv_read))
    if errs:
        raise CheckError("all_invalid: " + "；".join(errs))

    # ── 运动场：vx=2 整数平移（出帧像素排除）+ fractional + 部分 invalid ──
    mot_ds = OUT / "dataset_motion"
    mot_vel = make_velocity(WIDTH, HEIGHT, lambda x, y: (2.0, 0.0, 1.0))
    mot_gt0 = make_gt_pixels(WIDTH, HEIGHT)
    mot_gt1 = make_gt_pixels(WIDTH, HEIGHT, (0.5, -0.25, 0.125))
    write_dataset(mot_ds, mot_gt0, mot_gt1, mot_vel)
    mot_read = do_run("motion", mot_ds, DEFAULT_LAMBDA, src_gt=(mot_gt0, mot_gt1),
                      src_vel=mot_vel)
    ref_mot = reference_temporal(mot_read["out"], mot_read["gt"], mot_read["prev_out"],
                                 mot_read["prev_gt"], mot_read["vel"], WIDTH, HEIGHT,
                                 mot_read["vel_w"], mot_read["vel_h"], DEFAULT_LAMBDA)
    if not (0 < ref_mot["n_valid"] < WIDTH * HEIGHT):
        raise CheckError(f"motion: CPU N_valid={ref_mot['n_valid']} 不在 (0,W*H)（出帧未排除？）")
    errs, meta_mot = compare_reading(ref_mot, gpu_view(mot_read))
    if errs:
        raise CheckError("motion: " + "；".join(errs))

    frac_ds = OUT / "dataset_motion_frac"
    frac_vel = make_velocity(WIDTH, HEIGHT,
                             lambda x, y: (1.5, 0.5, 0.0 if (x + y) % 7 == 0 else 1.0))
    write_dataset(frac_ds, mot_gt0, mot_gt1, frac_vel)
    frac_read = do_run("motion_frac", frac_ds, DEFAULT_LAMBDA,
                       src_gt=(mot_gt0, mot_gt1), src_vel=frac_vel)
    ref_frac = reference_temporal(frac_read["out"], frac_read["gt"], frac_read["prev_out"],
                                  frac_read["prev_gt"], frac_read["vel"], WIDTH, HEIGHT,
                                  frac_read["vel_w"], frac_read["vel_h"], DEFAULT_LAMBDA)
    if not (0 < ref_frac["n_valid"] < WIDTH * HEIGHT):
        raise CheckError(f"motion_frac: CPU N_valid={ref_frac['n_valid']} 不在 (0,W*H)")
    errs, meta_frac = compare_reading(ref_frac, gpu_view(frac_read))
    if errs:
        raise CheckError("motion_frac: " + "；".join(errs))

    # ── render_scale=0.75：velocity 240×135 → 输出 320×180（网格映射/缩放）──
    RW, RH = 240, 135
    r075_ds = OUT / "dataset_r075"
    r075_vel = make_velocity(RW, RH, lambda x, y: (1.25, 0.75, 1.0))
    write_dataset(r075_ds, mot_gt0, mot_gt1, r075_vel, ow=WIDTH, oh=HEIGHT,
                  vel_w=RW, vel_h=RH)
    r075_read = do_run("render075", r075_ds, DEFAULT_LAMBDA, render_scale=0.75,
                       src_gt=(mot_gt0, mot_gt1), src_vel=r075_vel, vel_w=RW, vel_h=RH)
    ref_r075 = reference_temporal(r075_read["out"], r075_read["gt"],
                                  r075_read["prev_out"], r075_read["prev_gt"],
                                  r075_read["vel"], WIDTH, HEIGHT, RW, RH,
                                  DEFAULT_LAMBDA)
    if not (0 < ref_r075["n_valid"] < WIDTH * HEIGHT):
        raise CheckError(f"render075: CPU N_valid={ref_r075['n_valid']} 不在 (0,W*H)")
    errs, meta_r075 = compare_reading(ref_r075, gpu_view(r075_read))
    if errs:
        raise CheckError("render075: " + "；".join(errs))

    # ── 错帧：prev GT 换成另一帧 ──
    wrong_ds = OUT / "dataset_wrong_prev"
    wrong_prev = make_gt_pixels(WIDTH, HEIGHT, (-0.30, 0.45, -0.20))
    write_dataset(wrong_ds, wrong_prev, delta, zero_vel_valid)
    wrong_read = do_run("wrong_prev", wrong_ds, DEFAULT_LAMBDA,
                        src_gt=(wrong_prev, delta), src_vel=zero_vel_valid)
    ref_wrong = reference_temporal(wrong_read["out"], wrong_read["gt"],
                                   wrong_read["prev_out"], wrong_read["prev_gt"],
                                   wrong_read["vel"], WIDTH, HEIGHT,
                                   wrong_read["vel_w"], wrong_read["vel_h"], DEFAULT_LAMBDA)
    errs, meta_wrong = compare_reading(ref_wrong, gpu_view(wrong_read))
    if errs:
        raise CheckError("wrong_prev: " + "；".join(errs))
    if abs(ref_wrong["temporal_mean"] - refs["frozen_lam05"]["temporal_mean"]) < 0.01:
        raise CheckError("wrong_prev: 错帧时域均值变化太小（反锚无分辨力）")
    if abs(wrong_read["loss"] - fr05["loss"]) < 1e-5:
        raise CheckError("wrong_prev: 错帧 loss 与正确帧相同")
    # 反锚：把当前 GT 当 prev GT 的 CPU 镜像必须与 GPU 读数不符（错帧必被检出）。
    fr_rd = readings["frozen_lam05"]
    ref_mispair = reference_temporal(fr_rd["out"], fr_rd["gt"], fr_rd["prev_out"],
                                     fr_rd["gt"],  # 错配：prev GT = 当前 GT
                                     fr_rd["vel"], WIDTH, HEIGHT,
                                     fr_rd["vel_w"], fr_rd["vel_h"], DEFAULT_LAMBDA)
    errs_mis, _ = compare_reading(ref_mispair, gpu_view(readings["frozen_lam05"]))
    if not errs_mis:
        raise CheckError("反锚失败：prev GT 错配（用当前 GT 当 prev）没被判红")

    # ── 两跑逐位一致（frozen_lam05 同配置独立进程）──
    dup_ds = OUT / "dataset_frozen_dup"
    write_dataset(dup_ds, base, delta, zero_vel_valid)
    dup_read = do_run("frozen_lam05_dup", dup_ds, 0.05, src_gt=(base, delta),
                      src_vel=zero_vel_valid)
    shas_a = runs["frozen_lam05"]["shas"]
    shas_b = runs["frozen_lam05_dup"]["shas"]
    det = all(shas_a[k] == shas_b[k] for k in READBACK_ATTACHMENTS)
    if not det:
        bad = [k for k in READBACK_ATTACHMENTS if shas_a[k] != shas_b[k]]
        raise CheckError(f"两跑非确定（逐位不同附件: {bad}）")
    if abs(dup_read["loss"] - fr05["loss"]) > 1e-9:
        raise CheckError("两跑 loss 数值不同")

    result = {
        "width": WIDTH, "height": HEIGHT,
        "defaultLambda": DEFAULT_LAMBDA,
        "anchors": {
            "identity": {"loss": id_read["loss"], "spatial": id_read["sumSq"] / id_read["normalizer"]},
            "frozen": meta["frozen_lam05"],
            "frozen_lam00": meta["frozen_lam00"],
            "frozen_lam10": meta["frozen_lam10"],
            "all_invalid": meta_inv,
            "motion": meta_mot,
            "motion_frac": meta_frac,
            "render075": meta_r075,
            "wrong_prev": meta_wrong,
        },
        "lambdaScaling": {"spatial": sp, "temporal_mean": tm,
                          "fd_dL_dlambda": fd_lam, "fd_rel_err": fd_err / max(1e-12, abs(tm)),
                          "dparams_slope05": slope05, "dparams_slope10": slope10},
        "determinism": {"bitwise_sha_equal": det},
        "runs": {tag: {"frame": runs[tag]["frame"], "log": runs[tag]["log"],
                        "shas": runs[tag]["shas"],
                        "loss": readings[tag]["loss"],
                        "n_valid": readings[tag]["n_valid"]}
                 for tag in runs},
    }
    (OUT / "readings.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"[training_temporal_loss_check] raw FD wrt λ: FD={fd_lam:.9g} "
          f"解析={tm:.9g} rel={fd_err / max(1e-12, abs(tm)):.3g}")
    print(f"[training_temporal_loss_check] dParams slope(λ) sharpness={slope05[5]:.9g} "
          f"max_slope={max(abs(v) for v in slope05):.9g}")
    print(f"[training_temporal_loss_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


# ══════════════════════════════════════════════════════════════════ 纯 CPU selftest
def selftest() -> int:
    w, h = 6, 4
    n = w * h
    out = make_gt_pixels(w, h)
    zero_vel = make_velocity(w, h, lambda x, y: (0.0, 0.0, 1.0))
    checks = 0

    def expect_pass(tag: str, ref: dict, gpu: dict):
        nonlocal checks
        errs, _ = compare_reading(ref, gpu)
        if errs:
            raise CheckError(f"selftest 阳性 '{tag}' 被判红: {errs}")
        checks += 1

    def expect_red(tag: str, ref: dict, gpu: dict):
        nonlocal checks
        errs, _ = compare_reading(ref, gpu)
        if not errs:
            raise CheckError(f"selftest 反锚 '{tag}' 没被判红")
        checks += 1

    def gpu_of(ref: dict) -> dict:
        return {"loss": ref["loss"], "sumSq": ref["spatial_sum"],
                "normalizer": ref["normalizer"], "n_valid": ref["n_readout"],
                "dloss": list(ref["dloss"])}

    # 1) identity：out==gt、prev_out==out、prev_gt==gt、velocity 0 → 时域 0 / loss 0
    r_id = reference_temporal(out, list(out), list(out), list(out), zero_vel, w, h, w, h, 0.05)
    if abs(r_id["temporal_mean"]) > 1e-12 or abs(r_id["loss"]) > 1e-12:
        raise CheckError("selftest identity 参考不为 0")
    expect_pass("identity", r_id, gpu_of(r_id))
    checks += 1

    # 2) frozen history：pred 不变（out==prev_out）而 GT 变 → 时域项 >0 且被抓
    delta = make_gt_pixels(w, h, (0.4, -0.2, 0.1))
    r_fr = reference_temporal(out, delta, list(out), list(out), zero_vel, w, h, w, h, 0.05)
    if r_fr["temporal_mean"] <= 0.05:
        raise CheckError("selftest frozen 参考时域项太小")
    expect_pass("frozen", r_fr, gpu_of(r_fr))
    # 反锚：漏掉时域项（只报空间 loss）
    gpu_missing_temporal = gpu_of(r_fr)
    gpu_missing_temporal["loss"] = r_fr["spatial"]
    expect_red("missing_temporal_loss", r_fr, gpu_missing_temporal)
    # 反锚：漏 sign（时域梯度无符号）
    ref_nosign = dict(r_fr)
    scale = 0.05 / (3.0 * r_fr["n_valid"])
    dl_nosign = [0.0] * (n * 4)
    for i in range(n):
        d = r_fr["diffs"][i]
        base = i * 4
        for c in range(3):
            dl_nosign[base + c] = (2.0 * (out[base + c] - delta[base + c]) / (3.0 * n)
                                   + (scale if d is not None else 0.0))
    gpu_nosign = gpu_of(r_fr)
    gpu_nosign["dloss"] = dl_nosign
    expect_red("missing_sign", r_fr, gpu_nosign)
    # 反锚：符号翻转（等价于梯度朝 prev-out 方向 / 漏 detach 的符号错）
    dl_flip = list(r_fr["dloss"])
    for i in range(n):
        d = r_fr["diffs"][i]
        if d is None:
            continue
        base = i * 4
        for c in range(3):
            dl_flip[base + c] -= 2.0 * ref_sign(d[c]) * scale
    gpu_flip = gpu_of(r_fr); gpu_flip["dloss"] = dl_flip
    expect_red("flipped_temporal_grad", r_fr, gpu_flip)
    # 反锚：漏 detach（把 prev-out 也当可微同号再加一份 → 2× 时域梯度）
    dl_double = list(r_fr["dloss"])
    for i in range(n):
        d = r_fr["diffs"][i]
        if d is None:
            continue
        base = i * 4
        for c in range(3):
            dl_double[base + c] += ref_sign(d[c]) * scale
    gpu_double = gpu_of(r_fr); gpu_double["dloss"] = dl_double
    expect_red("missing_detach", r_fr, gpu_double)
    # 反锚：分母错（用 3*W*H 而非 3*N_valid；用部分 invalid 速度让两者可分辨）
    pv = make_velocity(w, h, lambda x, y: (0.0, 0.0, 0.0 if x == 0 else 1.0))
    r_part = reference_temporal(out, delta, list(out), list(out), pv, w, h, w, h, 0.05)
    if not (0 < r_part["n_valid"] < n):
        raise CheckError("selftest partial invalid N_valid 不在 (0,n)")
    expect_pass("partial_valid", r_part, gpu_of(r_part))
    scale_wrong = 0.05 / (3.0 * n)
    dl_wrong_denom = [0.0] * (n * 4)
    for i in range(n):
        d = r_part["diffs"][i]
        base = i * 4
        for c in range(3):
            dl_wrong_denom[base + c] = 2.0 * (out[base + c] - delta[base + c]) / (3.0 * n)
            if d is not None:
                dl_wrong_denom[base + c] += ref_sign(d[c]) * scale_wrong
    gpu_wd = gpu_of(r_part); gpu_wd["dloss"] = dl_wrong_denom
    expect_red("wrong_denominator", r_part, gpu_wd)

    # 3) 错帧：prev GT 换成当前 GT → 时域项变（frozen 0.05 vs wrong 0）
    r_wrong = reference_temporal(out, delta, list(out), delta, zero_vel, w, h, w, h, 0.05)
    if abs(r_wrong["temporal_mean"] - r_fr["temporal_mean"]) < 0.05:
        raise CheckError("selftest wrong-frame 时域均值没变")
    expect_red("wrong_frame_cpu_mirror", r_wrong, gpu_of(r_fr))
    checks += 1

    # 4) λ_T=0 退化：loss==spatial、dL 无时域分量
    r_lam0 = reference_temporal(out, delta, list(out), list(out), zero_vel, w, h, w, h, 0.0)
    if abs(r_lam0["loss"] - r_lam0["spatial"]) > 1e-12:
        raise CheckError("selftest λ=0 loss 未退化为空间 L2")
    expect_pass("lambda_zero", r_lam0, gpu_of(r_lam0))
    gpu_lam_leak = gpu_of(r_lam0)
    gpu_lam_leak["loss"] = r_lam0["spatial"] + 0.05 * r_lam0["temporal_mean"]
    expect_red("lambda_zero_leak", r_lam0, gpu_lam_leak)

    # 5) 全 invalid velocity（.z=0）→ 时域 0、N_valid=0
    inv_vel = make_velocity(w, h, lambda x, y: (1.0, -1.0, 0.0))
    r_inv = reference_temporal(out, delta, list(out), list(out), inv_vel, w, h, w, h, 0.05)
    if r_inv["n_valid"] != 0 or abs(r_inv["temporal_mean"]) > 1e-12:
        raise CheckError("selftest all-invalid 时域项不为 0")
    expect_pass("all_invalid", r_inv, gpu_of(r_inv))
    gpu_inv_bad = gpu_of(r_inv); gpu_inv_bad["n_valid"] = 1.0
    expect_red("all_invalid_nvalid_claim", r_inv, gpu_inv_bad)

    # 6) velocity 网格缩放（out 8x6, vel 4x3） + 缩放错变异
    def rand_pixels(rw: int, rh: int, seed: int) -> list[float]:
        state = seed & 0xFFFFFFFF
        vals: list[float] = []
        for _ in range(rw * rh):
            row = []
            for _c in range(3):
                state = (1664525 * state + 1013904223) & 0xFFFFFFFF
                row.append(float(state >> 8) / float(1 << 24))
            vals.extend(row + [1.0])
        return vals

    ow2, oh2, vw2, vh2 = 8, 6, 4, 3
    out2 = rand_pixels(ow2, oh2, 11)
    prev2 = rand_pixels(ow2, oh2, 23)
    prev_gt2 = rand_pixels(ow2, oh2, 37)
    gt2 = rand_pixels(ow2, oh2, 53)
    vel2 = make_velocity(vw2, vh2, lambda x, y: (1.0, 0.0, 1.0))
    r_scale = reference_temporal(out2, gt2, prev2, prev_gt2, vel2, ow2, oh2, vw2, vh2,
                                 0.05)
    expect_pass("velocity_scaling", r_scale, gpu_of(r_scale))
    # 缩放错（忘了乘 outRes/velRes）：用 vel_scale=(1,1) 构造错误读数
    r_unscaled = reference_temporal(out2, gt2, prev2, prev_gt2, vel2, ow2, oh2, vw2, vh2,
                                    0.05, vel_scale=(1.0, 1.0))
    if abs(r_unscaled["temporal_mean"] - r_scale["temporal_mean"]) < 1e-6:
        raise CheckError("selftest velocity 缩放变异样本无分辨力")
    expect_red("velocity_scaling_mutant", r_scale, gpu_of(r_unscaled))

    # 7) 首帧跳过（temporalActive=0）：项=0 / 梯度=0，即使速度与 GT 差在场
    r_first = reference_temporal(out, delta, list(out), list(out), zero_vel, w, h, w, h,
                                 0.05, active=False)
    if r_first["n_valid"] != 0 or abs(r_first["loss"] - r_first["spatial"]) > 1e-12:
        raise CheckError("selftest 首帧未跳过时域项")
    expect_pass("first_frame_skip", r_first, gpu_of(r_first))
    gpu_first_bad = gpu_of(r_first)
    gpu_first_bad["loss"] = r_fr["loss"]
    expect_red("first_frame_leak", r_first, gpu_first_bad)

    print(f"[training_temporal_loss_check] selftest PASS（阳性 {checks} 项判定）")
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
        print(f"[training_temporal_loss_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
