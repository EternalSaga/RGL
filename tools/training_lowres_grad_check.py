#!/usr/bin/env python3
"""training_lowres_grad_check —— 阶段 3B-2b-2c dev-only 低分辨率反向链真 GPU 夹具（stdlib-only）。

只做编排与对拍；判据本体在引擎图内：
  1. 合成 `gt-dynamic-seq-v1` 数据集（输出分辨率 320x180）；
  2. staging 配置（`aa=fsr` + `render_scale=0.5`（render 160x90 / 输出 320x180，真 2x 上采样）+
     `subsystems.lua` 声明 `training` + `training.lua enabled=true` + `fsr.temporal=true` +
     `fsr.jitter=true` + 帧驱动运动 `frame_yaw` + `fixed_frame_time_ms` 去墙钟）并在 staging
     `runtime.lua` 的 `fsr.tunables` 表里直写被测旋钮；`/readback` 锚定绝对帧 2（K=1；
     帧 2 的上一帧 accumulation=1/3 < 0.9 ⟹ pass6 gate 关、intermediate_fp16x1 恒 0 ⟹ 反向
     可由「pass5 adjoint + pass7 mask 邻接转置」完整解释，pass6 adjoint 留下刀）；
  3. `/readback` 取 `upscale_out` / `training_gt` / `training_dloss` /
     `training_loss_readout` / `training_dparams_readout`；`/state` 确认 9 条训练 pass +
     17 枚训练附件；
  4. 主判据 = `training_dparams_readout.shadingChangeScale`（解析，pass5 重放 + pass7 LR
     转置）vs raw GPU forward loss 4 阶中心差分，**三独立 base + 同 base 两档 h** 证据：
       · base=1.0（h=0.5，点 0/0.5/1/1.5/2）；
       · base=2.0（主档 h=1.0，点 0/1/2/3/4；同 base 诊断档 h=0.5，点 1/1.5/2/2.5/3）；
       · base=3.0（h=0.5，点 2/2.5/3/3.5/4）。
     主判据容差 1.5%（实测三 base rel 分别 ~0.55%/0.93%/0.18%），base2 h=0.5 诊断档
     ≤5%（实测 ~3.05%，同号同量级；量化噪声使 FD 误差随 h 变小增大，如实记录不硬调）。
     `frame_yaw=0.005`（0.002–0.003 时 shading_change 信号贴近 r8/loss 量化底噪，FD 不确定；
     0.005 时 shading 信号单调且未饱和）。另测结构性零梯度 `reactivenessScale`（默认 0 遮罩）
     与 `accumulationAddedPerFrame`（K=1 下当帧 mask.a 不含 +added；注意 raw loss 帧 2 经
     帧 1 存下的 updated.y 有前向跨帧依赖，夹具在 readings 里同时记录帧 2 raw FD 与帧 1
     raw FD 以如实区分「反向 detach」与「前向历史」）。
     `minDisocclusionAccumulation`（仅 disocclusion>0 有梯度）：base=-1/3，主档 h=0.1
     （点 -0.533/-0.433/-0.333/-0.233/-0.133）与 h=0.2（点 -0.733/-0.533/-0.333/-0.133/
     +0.067）两档都同号同量级，容差 12%（实测约 10.8%/9.6%；h=0.05 诊断档 ~22.7% 更差，
     作为量化噪声证据记录；残差来源 = updateAccumulation 量化门 stop-grad + mask.a rgba8
     截断/量化令 loss 分段常数，如实记录不换光滑代理）。
  5. 两跑 base/base2（`shade_1` 重复）全部回读附件 SHA256 逐位一致；读数落盘
     `build/training_fixture_lowres_grad/readings.json`。

`--selftest`：纯 CPU 阳性+反锚自检（不碰 GPU）：差分符号翻/零梯度；删
`training_accum_lr_adjoint`/`training_reactivity_adjoint`/漏 `training_reactivity_partial`
必判红；三段固定顺序归约漏块/逆序必判红；seed 通道错位必判红；LR 转置窗口覆盖与伴随恒等
阳性+缩小窗口反锚。

退出码：0 = 全部通过；1 = 前置/采集/数值/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import json
import math
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD_KDX = ROOT / "build" / "kdx"
EXE = BUILD_KDX / "kdx"
OUT = ROOT / "build" / "training_fixture_lowres_grad"
STAGING = BUILD_KDX / ".training_lowres_grad_staging"
WIDTH, HEIGHT = 320, 180
RENDER_SCALE = 0.5
BASE_SHADING = 1.0
BASE_SHADING_HI = 2.0
BASE_SHADING_INDEP = 3.0
STENCIL_H = 0.5
STENCIL_H_BASE2 = 1.0
STENCIL_H_BASE2_HALF = 0.5
BASE_ADDED = 1.0 / 3.0
ADDED_H = 0.1
BASE_MIN_DISOCC = -1.0 / 3.0
MIN_DISOCC_H = 0.1
MIN_DISOCC_H2 = 0.2
MIN_DISOCC_DIAG_H = 0.05
BASE_REACT = 1.0
REACT_PROBE = 0.5
FRAME_YAW = 0.005
ANCHOR_FRAME = 2
READBACK_ATTACHMENTS = ["upscale_out", "training_gt", "training_dloss",
                        "training_loss_readout", "training_dparams_readout"]
EXPECTED_TRAINING_PASSES = ["training_gt_upload", "training_loss", "training_loss_reduce",
                            "training_rcas_adjoint", "training_accum_adjoint",
                            "training_accum_lr_adjoint", "training_instability_adjoint",
                            "training_reactivity_adjoint", "training_dparams_reduce"]
EXPECTED_TRAINING_ATTACHMENTS = [
    "training_gt", "training_dloss", "training_loss_partial", "training_loss_readout",
    "training_rcas_dinput", "training_dparams_partial", "training_accum_partial",
    "training_accum_dmask_local", "training_accum_dluma_local", "training_accum_dmask",
    "training_accum_dluma", "training_reactivity_partial", "training_instability_dmask",
    "training_dparams_readout", "training_gt_buffer", "training_loss_scalar",
    "training_dparams",
]
# 实测容差（落盘 readings 里写清理由）：三个独立 base 的稳定 stencil 实测 rel
# 0.55%/0.93%/0.18%（信号 ~2.5–3.4e-6；残差来源 = upscale_out rgba16 量化 + pass5 mask
# rgba8 量化），主判据取 1.5%（旧版 5% 收紧 3.3 倍）；base2 的 h=0.5 诊断档实测 ~3.05%
# 同号同量级（量化噪声随 1/h 放大），取 5% 仅作同 base 多档 h 诊断。minDisocclusion 实测
# h=0.1/0.2 分别 ~10.8%/9.6%（stop-grad 量化门 + mask.a rgba8 截断/量化令 loss 分段常数），
# 取 12%（旧版 15% 收紧；不放宽掩盖），h=0.05 诊断 ~22.7% 记录为量化噪声证据。
SHADING_REL_TOL = 0.015
SHADING_ABS_TOL = 1e-7
SHADING_DIAG_REL_TOL = 0.05
MIN_DIS_REL_TOL = 0.12
MIN_DIS_ABS_TOL = 1e-7

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402


class CheckError(RuntimeError):
    pass


def sha256_bytes(data: bytes) -> str:
    import hashlib
    return hashlib.sha256(data).hexdigest()


def f32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def pack_raw(width: int, height: int, format_tag: str, payload: bytes) -> bytes:
    tag = format_tag.encode("ascii")
    if len(tag) >= 24:
        raise CheckError(f"format tag too long: {format_tag!r}")
    bpp = {"rgba32_sfloat": 16, "rgba16_sfloat": 8}[format_tag]
    header = struct.pack("<8sIIII24sQQ", b"KDXRAW01", width, height, bpp, len(tag),
                         tag + b"\0" * (24 - len(tag)), len(payload), 0)
    return header + payload


def parse_raw(path: Path) -> tuple[dict, bytes]:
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


def decode_f32_rgba(payload: bytes) -> list[float]:
    if len(payload) % 16 != 0:
        raise CheckError("rgba32 payload 不是 16B 对齐")
    return list(struct.unpack(f"<{len(payload) // 4}f", payload))


def decode_f16_rgba(payload: bytes) -> list[float]:
    if len(payload) % 8 != 0:
        raise CheckError("rgba16 payload 不是 8B 对齐")
    return list(struct.unpack(f"<{len(payload) // 2}e", payload))


def make_gt_pixels(w: int, h: int) -> list[float]:
    vals: list[float] = []
    for y in range(h):
        for x in range(w):
            r = (x + 0.5) / float(w)
            g = (y + 0.5) / float(h)
            b = 0.2 + 0.3 * float((x * 7 + y * 13) % 17) / 17.0
            vals.extend((r, g, b, 1.0))
    return vals


def write_dataset(root: Path, w: int, h: int) -> list[float]:
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    gt = make_gt_pixels(w, h)
    payload = struct.pack(f"<{len(gt)}f", *gt)
    (root / "gt.raw").write_bytes(pack_raw(w, h, "rgba32_sfloat", payload))
    manifest = {"schema": "gt-dynamic-seq-v1",
                "frames": [{"gt": {"file": "gt.raw", "format": "rgba32_sfloat",
                                   "width": w, "height": h}}]}
    (root / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return gt


def fd4(l0: float, l1: float, l3: float, l4: float, h: float) -> float:
    """4 阶 5 点中心差分：(-f(x+2h)+8f(x+h)-8f(x-h)+f(x-2h))/(12h)。"""
    return (-l4 + 8.0 * l3 - 8.0 * l1 + l0) / (12.0 * h)


def compare_fd(gpu_grad: float, fd: float, rel_tol: float = SHADING_REL_TOL,
               abs_tol: float = SHADING_ABS_TOL,
               require_nonzero: bool = True) -> tuple[list[str], dict]:
    errors: list[str] = []
    if not (math.isfinite(gpu_grad) and math.isfinite(fd)):
        errors.append(f"梯度非有限: gpu={gpu_grad} fd={fd}")
    if require_nonzero and gpu_grad == 0.0:
        errors.append("解析梯度恒 0（未写/参数读错/链断）")
    diff = abs(gpu_grad - fd)
    limit = abs_tol + rel_tol * max(abs(fd), abs(gpu_grad))
    if diff > limit:
        errors.append(f"解析/raw FD 不符: gpu={gpu_grad!r} fd={fd!r} "
                      f"diff={diff!r} limit={limit!r}")
    return errors, {"gpu_grad": gpu_grad, "fd": fd, "abs_diff": diff, "limit": limit,
                    "rel_diff": diff / max(1e-12, abs(fd))}


def verify_state_passes(pass_names: list[str]) -> list[str]:
    errors = []
    for want in EXPECTED_TRAINING_PASSES:
        if want not in pass_names:
            errors.append(f"/state 图里缺训练 pass '{want}'")
    return errors


def verify_state_attachments(att_names: list[str]) -> list[str]:
    errors = []
    for want in EXPECTED_TRAINING_ATTACHMENTS:
        if want not in att_names:
            errors.append(f"/state 能力段缺训练附件 '{want}'")
    return errors


# ── 三段固定顺序归约模型（与 training_dparams_reduce.comp.slang 同序：
#    rcas 全块 → accum 全块 → reactivity 全块；f32 逐步舍入）─────────────────────────
def fixed_order_sum(values: list[float]) -> float:
    acc = 0.0
    for v in values:
        acc = f32(acc + f32(v))
    return acc


def reduce_partials_model(rcas_velocity_blocks: list[float],
                          accum_velocity_blocks: list[float],
                          reactivity_blocks: list[float],
                          order: str = "rcas_accum_react") -> tuple[float, float]:
    """返回 (velocity, shadingChangeScale) 的模型归约值。"""
    rv = fixed_order_sum(rcas_velocity_blocks)
    av = fixed_order_sum(accum_velocity_blocks)
    if order == "rcas_accum_react":
        vel = f32(rv + av)
        shading = fixed_order_sum(reactivity_blocks)
    elif order == "accum_then_rcas":
        vel = f32(av + rv)
        shading = fixed_order_sum(reactivity_blocks)
    elif order == "react_reversed":
        vel = f32(rv + av)
        shading = fixed_order_sum(list(reversed(reactivity_blocks)))
    else:
        raise CheckError(f"unknown order {order!r}")
    return vel, shading


def check_reduced_value(model_value: float, reference: float, what: str) -> list[str]:
    errors = []
    if f32(model_value) != f32(reference):
        errors.append(f"{what}: model={model_value!r} != reference={reference!r}")
    return errors


# ── LR 转置窗口 / 伴随恒等 CPU 模型（自检用；与 training_accum_lr_adjoint shader 同式）──
def clamp_uv(uv: tuple[float, float], tex: tuple[int, int],
             res: tuple[int, int]) -> tuple[float, float]:
    lx = uv[0] * tex[0]
    ly = uv[1] * tex[1]
    lx = max(0.5, min(lx, tex[0] - 0.5))
    ly = max(0.5, min(ly, tex[1] - 0.5))
    return (lx / res[0], ly / res[1])


def hr_uv(p: tuple[int, int], upscale: tuple[int, int]) -> tuple[float, float]:
    return ((p[0] + 0.5) / upscale[0], (p[1] + 0.5) / upscale[1])


def lr_sample_uv(p: tuple[int, int], render: tuple[int, int],
                 upscale: tuple[int, int], max_render: tuple[int, int],
                 jitter: tuple[float, float], use_jitter: bool) -> tuple[float, float]:
    u = hr_uv(p, upscale)
    if use_jitter:
        u = (u[0] + jitter[0] / render[0], u[1] + jitter[1] / render[1])
    return clamp_uv(u, render, max_render)


def bilinear_weights_to_texel(uv: tuple[float, float], tex: tuple[int, int],
                              q: tuple[int, int]) -> float:
    px = uv[0] * tex[0] - 0.5
    py = uv[1] * tex[1] - 0.5
    fx = px - math.floor(px)
    fy = py - math.floor(py)
    bx = math.floor(px)
    by = math.floor(py)
    weights = ((1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy)
    offsets = ((0, 0), (1, 0), (0, 1), (1, 1))
    total = 0.0
    for w, (ox, oy) in zip(weights, offsets):
        if w == 0.0:
            continue
        cx = max(0, min(bx + ox, tex[0] - 1))
        cy = max(0, min(by + oy, tex[1] - 1))
        if (cx, cy) == q:
            total += w
    return total


def axis_window(q: float, shift: float, render: float, upscale: float,
                max_render: float, margin: int = 1) -> tuple[int, int]:
    clamped_lo = (q - 0.5) * (max_render / render)
    clamped_hi = (q + 1.5) * (max_render / render)
    if clamped_lo > render - 0.5 or clamped_hi < 0.5:
        return (1, 0)
    scale = render / upscale
    max_p = upscale - 1.0
    p_lo = -1.0
    p_hi = max_p + 1.0
    if clamped_lo > 0.5:
        p_lo = (clamped_lo - shift) / scale - 0.5
    if clamped_hi < render - 0.5:
        p_hi = (clamped_hi - shift) / scale - 0.5
    p_lo = max(-2.0, min(p_lo, max_p + 2.0))
    p_hi = max(-2.0, min(p_hi, max_p + 2.0))
    max_pi = int(upscale) - 1
    lo = max(0, min(int(math.floor(p_lo)) - margin, max_pi))
    hi = max(0, min(int(math.ceil(p_hi)) + margin, max_pi))
    if lo > hi:
        return (1, 0)
    return (lo, hi)


def transpose_window_covers(render: tuple[int, int], upscale: tuple[int, int],
                            max_render: tuple[int, int], jitter: tuple[float, float],
                            margin: int = 1) -> list[str]:
    """对每个 LR texel q 验证：所有前向 footprint 命中 q 的 HR p 都在窗口内。"""
    errors: list[str] = []
    for use_jitter in (False, True):
        shift = jitter if use_jitter else (0.0, 0.0)
        for qy in range(render[1]):
            for qx in range(render[0]):
                q = (qx, qy)
                lo_x, hi_x = axis_window(qx, shift[0], float(render[0]),
                                         float(upscale[0]), float(max_render[0]), margin)
                lo_y, hi_y = axis_window(qy, shift[1], float(render[1]),
                                         float(upscale[1]), float(max_render[1]), margin)
                for py in range(upscale[1]):
                    for px in range(upscale[0]):
                        uv = lr_sample_uv((px, py), render, upscale, max_render, jitter,
                                          use_jitter)
                        w = bilinear_weights_to_texel(uv, render, q)
                        if w == 0.0:
                            continue
                        if not (lo_x <= px <= hi_x and lo_y <= py <= hi_y):
                            errors.append(
                                f"窗口漏像素 q={q} p=({px},{py}) jitter={use_jitter} "
                                f"w={w} win=({lo_x}..{hi_x},{lo_y}..{hi_y})")
                            return errors
    return errors


def transpose_adjoint_identity_check(render: tuple[int, int], upscale: tuple[int, int],
                                     max_render: tuple[int, int],
                                     jitter: tuple[float, float]) -> list[str]:
    """伴随恒等：<g_hr, B x_lr> == <T g_hr, x_lr>（有限域小网格）。"""
    errors: list[str] = []
    # 确定性伪随机场（避免 import random 状态漂移）
    def val(a: int, b: int) -> float:
        return math.sin(0.7 * a + 1.3 * b + 0.11)
    x_lr = [[val(qx, qy) for qx in range(render[0])] for qy in range(render[1])]
    g_hr = [[val(px + 3, py + 5) for px in range(upscale[0])] for py in range(upscale[1])]
    for use_jitter in (False, True):
        # 正向采样 B x at each HR p
        lhs = 0.0
        for py in range(upscale[1]):
            for px in range(upscale[0]):
                uv = lr_sample_uv((px, py), render, upscale, max_render, jitter, use_jitter)
                far = 0.0
                for qy in range(render[1]):
                    for qx in range(render[0]):
                        w = bilinear_weights_to_texel(uv, render, (qx, qy))
                        if w != 0.0:
                            far += w * x_lr[qy][qx]
                lhs += g_hr[py][px] * far
        # 转置 T g at each LR q（窗口枚举）
        rhs = 0.0
        shift = jitter if use_jitter else (0.0, 0.0)
        for qy in range(render[1]):
            for qx in range(render[0]):
                lo_x, hi_x = axis_window(qx, shift[0], float(render[0]),
                                         float(upscale[0]), float(max_render[0]))
                lo_y, hi_y = axis_window(qy, shift[1], float(render[1]),
                                         float(upscale[1]), float(max_render[1]))
                acc = 0.0
                for py in range(lo_y, hi_y + 1):
                    for px in range(lo_x, hi_x + 1):
                        uv = lr_sample_uv((px, py), render, upscale, max_render, jitter,
                                          use_jitter)
                        w = bilinear_weights_to_texel(uv, render, (qx, qy))
                        if w != 0.0:
                            acc += w * g_hr[py][px]
                rhs += acc * x_lr[qy][qx]
        if abs(lhs - rhs) > 1e-6 * max(1.0, abs(lhs)):
            errors.append(f"LR 转置伴随恒等失败 jitter={use_jitter}: lhs={lhs} rhs={rhs}")
    return errors


# ── staging / engine 运行 ────────────────────────────────────────────────────────────
def insert_tunable(runtime_path: Path, key: str, value: float) -> None:
    text = runtime_path.read_text(encoding="utf-8")
    if "tunables = {" in text:
        raise CheckError(f"{runtime_path} 已有 tunables 表（staging 不干净）")
    m = re.search(r"^([ \t]*)fsr = \{\s*$", text, re.M)
    if not m:
        raise CheckError(f"{runtime_path} 找不到 fsr = {{ 块（staging 模板变了）")
    indent = m.group(1) + "    "
    insert = f"{indent}tunables = {{ {key} = {value:.17g} }},\n"
    pos = m.end() + 1
    runtime_path.write_text(text[:pos] + insert + text[pos:], encoding="utf-8")


def stage_training_configs(dataset: Path, port: int, tunable_key: str,
                           tunable_value: float) -> None:
    smoke.STAGING = STAGING
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=RENDER_SCALE,
                        aa="fsr", fsr_temporal=True, fsr_jitter=True, rpc_port=port)
    (STAGING / "subsystems.lua").write_text(
        '--!role config engine\nreturn {\n'
        '    { name = "shader_playground", config = "playground.lua" },\n'
        '    { name = "training", config = "training.lua" },\n'
        '}\n', encoding="utf-8")
    (STAGING / "training.lua").write_text(
        '--!role config engine\nreturn {\n'
        '    enabled = true,\n'
        f'    dataset = "{dataset.as_posix()}",\n'
        '    frame_index = 0,\n'
        '    loss = "l2",\n'
        '}\n', encoding="utf-8")
    cam_path = STAGING / "camera.lua"
    cam = cam_path.read_text(encoding="utf-8")
    if "frame_yaw = 0.0," not in cam:
        raise CheckError(f"{cam_path} 找不到 frame_yaw = 0.0 锚点（模板变了）")
    cam_path.write_text(cam.replace("frame_yaw = 0.0,", f"frame_yaw = {FRAME_YAW},",
                                    1), encoding="utf-8")
    rt_path = STAGING / "runtime.lua"
    rt_text = rt_path.read_text(encoding="utf-8")
    if "fixed_frame_time_ms = 0.0" not in rt_text:
        raise CheckError(f"{rt_path} 找不到 fixed_frame_time_ms = 0.0（模板变了）")
    rt_path.write_text(rt_text.replace("fixed_frame_time_ms = 0.0",
                                       "fixed_frame_time_ms = 16.666666666666668", 1),
                       encoding="utf-8")
    insert_tunable(rt_path, tunable_key, tunable_value)


def run_once(tag: str, dataset: Path, port: int, log_path: Path, out_dir: Path,
             anchor_frame: int) -> dict:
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
            reply = smoke.rpc(port, "/readback",
                              {"dir": str(out_dir), "prefix": "lr_",
                               "attachments": READBACK_ATTACHMENTS,
                               "start_frame": anchor_frame}, timeout=120)
            if reply.get("frame") != anchor_frame:
                raise CheckError(f"{tag}: /readback 回包 frame={reply.get('frame')!r} ≠ "
                                 f"锚点 {anchor_frame}")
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
    return {"tag": tag, "log": str(log_path), "manifest": str(manifest_path),
            "shas": {n: sha256_bytes(by_name[n].read_bytes()) for n in READBACK_ATTACHMENTS},
            "by_name": by_name, "passes": pass_names, "attachments": att_names,
            "frame": reply.get("frame", -1)}


def read_reading(run: dict) -> dict:
    out_meta, out_payload = parse_raw(run["by_name"]["upscale_out"])
    loss_meta, loss_payload = parse_raw(run["by_name"]["training_loss_readout"])
    dp_meta, dp_payload = parse_raw(run["by_name"]["training_dparams_readout"])
    if (out_meta["width"], out_meta["height"]) != (WIDTH, HEIGHT):
        raise CheckError(f"upscale_out 尺寸 {out_meta['width']}x{out_meta['height']} 不符")
    if (loss_meta["width"], loss_meta["height"]) != (1, 1):
        raise CheckError("training_loss_readout 不是 1x1")
    if (dp_meta["width"], dp_meta["height"]) != (3, 1):
        raise CheckError(f"training_dparams_readout 尺寸 {dp_meta['width']}x{dp_meta['height']} ≠ 3x1")
    loss = decode_f32_rgba(loss_payload)
    dp = decode_f32_rgba(dp_payload)
    if len(loss) != 4 or len(dp) != 12:
        raise CheckError("readout payload 元素数不符（loss=4 / dparams=12）")
    return {"loss": loss[0], "sumSq": loss[1], "normalizer": loss[2], "dparams": dp,
            "velocity_grad": dp[0], "react_grad": dp[1], "shading_grad": dp[2],
            "added_grad": dp[3], "min_dis_grad": dp[4],
            "rcas_cfg0_grad": dp[5], "rcas_tail": dp[6:9],
            "out": decode_f16_rgba(out_payload)}


def run_config(tag: str, dataset: Path, key: str, value: float,
               anchor: int = ANCHOR_FRAME) -> dict:
    port = smoke.pick_rpc_port()
    stage_training_configs(dataset, port, key, value)
    log_path = OUT / f"engine_{tag}.log"
    run = run_once(tag, dataset, port, log_path, OUT / tag, anchor)
    errors = verify_state_passes(run["passes"]) + verify_state_attachments(run["attachments"])
    if errors:
        raise CheckError(f"{tag}: " + "；".join(errors))
    reading = read_reading(run)
    print(f"[training_lowres_grad_check] {tag}: {key}={value:.6g} frame={anchor} "
          f"loss={reading['loss']:.9g} react={reading['react_grad']:.9g} "
          f"shading={reading['shading_grad']:.9g} added={reading['added_grad']:.9g} "
          f"minDis={reading['min_dis_grad']:.9g}")
    return {"run": run, "reading": reading, "key": key, "value": value, "anchor": anchor}


def output_diff_evidence(run_a: dict, run_b: dict) -> dict:
    """两跑 upscale_out（rgba16）逐像素差读数（量化噪声证据；只统计 RGB，与 loss 同口径）。"""
    _, pa = parse_raw(run_a["by_name"]["upscale_out"])
    _, pb = parse_raw(run_b["by_name"]["upscale_out"])
    a = decode_f16_rgba(pa)
    b = decode_f16_rgba(pb)
    n = len(a) // 4
    changed_pix = 0
    changed_comp = 0
    sum_abs = 0.0
    max_abs = 0.0
    for i in range(n):
        pix_changed = False
        for c in range(3):
            d = abs(a[4 * i + c] - b[4 * i + c])
            if d > 0.0:
                changed_comp += 1
                sum_abs += d
                max_abs = max(max_abs, d)
                pix_changed = True
        if pix_changed:
            changed_pix += 1
    return {"changedPixels": changed_pix, "totalPixels": n,
            "changedComponents": changed_comp,
            "meanAbsChangedComponent": sum_abs / max(1, changed_comp),
            "maxAbsChange": max_abs}


def shading_stencil(results: dict, base_tag: str, base: float, h: float,
                    tags: list[str], rel_tol: float) -> tuple[list[str], dict]:
    """4 阶 stencil（l0/l1/l3/l4 = base∓2h/base∓h）+ 解析对拍 + 同号检查。"""
    analytical = results[base_tag]["reading"]["shading_grad"]
    l0, l1, l3, l4 = (results[t]["reading"]["loss"] for t in tags)
    fd = fd4(l0, l1, l3, l4, h)
    errors, summary = compare_fd(analytical, fd, rel_tol, SHADING_ABS_TOL)
    sign_same = (analytical == 0.0 and fd == 0.0) or (analytical * fd > 0.0)
    if not sign_same:
        errors.append(f"符号不一致: analytic={analytical!r} fd={fd!r}")
    summary.update({"base": base, "h": h, "tags": tags, "sign_same": sign_same,
                    "rel_tol": rel_tol})
    return errors, summary


def min_dis_stencil(results: dict, base_tag: str, h: float, tags: list[str],
                    rel_tol: float | None) -> tuple[list[str], dict]:
    """minDis 4 阶 stencil；rel_tol=None = 仅诊断记录（不算失败）。"""
    analytical = results[base_tag]["reading"]["min_dis_grad"]
    l0, l1, l3, l4 = (results[t]["reading"]["loss"] for t in tags)
    fd = fd4(l0, l1, l3, l4, h)
    summary = {"h": h, "tags": tags, "fd": fd, "analytic": analytical,
               "abs_diff": abs(analytical - fd),
               "rel_diff": abs(analytical - fd) / max(1e-12, abs(fd))}
    errors: list[str] = []
    if not (math.isfinite(analytical) and math.isfinite(fd)):
        errors.append(f"梯度非有限: analytic={analytical} fd={fd}")
    if analytical == 0.0:
        if abs(fd) > 1e-7:
            errors.append(f"解析=0 但 raw FD={fd!r} 非 0")
    elif rel_tol is not None:
        summary["rel_tol"] = rel_tol
        sign_same = analytical * fd > 0.0
        summary["sign_same"] = sign_same
        if not sign_same:
            errors.append(f"符号不一致: analytic={analytical!r} fd={fd!r}")
        diff = abs(analytical - fd)
        limit = SHADING_ABS_TOL + rel_tol * max(abs(fd), abs(analytical))
        summary["limit"] = limit
        if diff > limit:
            errors.append(f"minDisocclusion raw FD 不符: analytic={analytical!r} "
                          f"fd={fd!r} diff={diff!r} limit={limit!r}")
    return errors, summary


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    dataset = OUT / "dataset"
    write_dataset(dataset, WIDTH, HEIGHT)
    results: dict[str, dict] = {}

    def go(tag: str, key: str, value: float, anchor: int = ANCHOR_FRAME) -> None:
        results[tag] = run_config(tag, dataset, key, value, anchor)

    # 1) shadingChangeScale：9 个点覆盖三个独立 base 的 4 阶 stencil（base1 h0.5 /
    #    base2 h1.0 主档 + base2 h0.5 诊断 / base3 h0.5）。点 0/0.5/1/1.5/2/2.5/3/3.5/4。
    shading_points = [("shade_0", 0.0), ("shade_05", 0.5), ("shade_1", 1.0),
                      ("shade_15", 1.5), ("shade_2", 2.0), ("shade_25", 2.5),
                      ("shade_3", 3.0), ("shade_35", 3.5), ("shade_4", 4.0)]
    for tag, val in shading_points:
        go(tag, "shading_change_scale", val)
    go("shade_1_dup", "shading_change_scale", 1.0)  # 两跑确定性（同一 base1 配置）

    # 2) reactivenessScale 结构性零（默认 0 遮罩；raw loss 两档应逐位相同）。
    go("react_lo", "reactiveness_scale", REACT_PROBE)
    go("react_hi", "reactiveness_scale", 2.0 - REACT_PROBE)

    # 3) accumulationAddedPerFrame 结构性零（K=1 当帧 mask.a 不含 +added）。
    #    帧 2 前向经帧 1 存下的 updated.y 有跨帧历史依赖：2 点中心差分记录非零；
    #    帧 1（reset 清零）2 点中心差分应精确 0。
    go("added_f2_lo", "accumulation_added_per_frame", BASE_ADDED - ADDED_H)
    go("added_f2_hi", "accumulation_added_per_frame", BASE_ADDED + ADDED_H)
    go("added_f1_lo", "accumulation_added_per_frame", BASE_ADDED - ADDED_H, anchor=1)
    go("added_f1_hi", "accumulation_added_per_frame", BASE_ADDED + ADDED_H, anchor=1)

    # 4) minDisocclusionAccumulation（base=-1/3 = shade_1 配置；h=0.1 主档 + h=0.2 一致性
    #    + h=0.05 噪声诊断）。覆盖 base∓0.4/0.2/0.1/0.05。
    min_dis_points = [
        ("md_m0733", BASE_MIN_DISOCC - 0.4),
        ("md_m0533", BASE_MIN_DISOCC - 0.2),
        ("md_m0433", BASE_MIN_DISOCC - 0.1),
        ("md_m0383", BASE_MIN_DISOCC - 0.05),
        ("md_m0283", BASE_MIN_DISOCC + 0.05),
        ("md_m0233", BASE_MIN_DISOCC + 0.1),
        ("md_m0133", BASE_MIN_DISOCC + 0.2),
        ("md_p0067", BASE_MIN_DISOCC + 0.4),
    ]
    for tag, val in min_dis_points:
        go(tag, "min_disocclusion_accumulation", val)

    # 所有 run 的结构性零字段：reactivenessScale/accumulationAddedPerFrame 解析恒 0；
    # rcasConfigGrad[1..3] 恒 0。
    for tag, item in results.items():
        dp = item["reading"]["dparams"]
        if dp[1] != 0.0:
            raise CheckError(f"{tag}: reactivenessScale 解析梯度={dp[1]} 非 0（默认遮罩 0）")
        if dp[3] != 0.0:
            raise CheckError(f"{tag}: accumulationAddedPerFrame 解析梯度={dp[3]} 非 0（K=1 仅下帧）")
        for idx, val in enumerate(item["reading"]["rcas_tail"]):
            if val != 0.0:
                raise CheckError(f"{tag}: rcasConfigGrad[{idx + 1}]={val} 非 0")
    base1 = results["shade_1"]["reading"]
    base2 = results["shade_2"]["reading"]
    base3 = results["shade_3"]["reading"]
    if not math.isfinite(base1["rcas_cfg0_grad"]) or base1["rcas_cfg0_grad"] == 0.0:
        raise CheckError(f"shade_1 rcasConfigGrad[0]={base1['rcas_cfg0_grad']!r} 非有限/恒 0"
                         "（reduce 扩展把 rcas 字段弄丢）")

    # 主判据：shadingChangeScale 4 阶 stencil（三独立 base）vs 解析。
    shading_specs = [
        ("base1_h05", "shade_1", 1.0, 0.5,
         ["shade_0", "shade_05", "shade_15", "shade_2"], SHADING_REL_TOL),
        ("base2_h10", "shade_2", 2.0, 1.0,
         ["shade_0", "shade_1", "shade_3", "shade_4"], SHADING_REL_TOL),
        ("base3_h05", "shade_3", 3.0, 0.5,
         ["shade_2", "shade_25", "shade_35", "shade_4"], SHADING_REL_TOL),
        ("base2_h05_diag", "shade_2", 2.0, 0.5,
         ["shade_1", "shade_15", "shade_25", "shade_3"], SHADING_DIAG_REL_TOL),
    ]
    shading_results = {}
    shading_errors: list[str] = []
    for name, base_tag, base_val, h, tags, rel_tol in shading_specs:
        errs, summ = shading_stencil(results, base_tag, base_val, h, tags, rel_tol)
        summ["name"] = name
        shading_results[name] = summ
        shading_errors.extend(f"{name}: {e}" for e in errs)
    main_shading = [shading_results[k] for k in ("base1_h05", "base2_h10", "base3_h05")]

    # reactivenessScale raw FD（两档 loss 应逐位相同）。
    react_lo_loss = results["react_lo"]["reading"]["loss"]
    react_hi_loss = results["react_hi"]["reading"]["loss"]
    fd_react = (react_hi_loss - react_lo_loss) / (2.0 - 2 * REACT_PROBE)
    react_raw = {"fd": fd_react, "abs_loss_diff": abs(react_hi_loss - react_lo_loss),
                 "bitwise_loss_equal": react_lo_loss == react_hi_loss}
    if abs(fd_react) > 1e-12:
        raise CheckError(f"reactivenessScale raw FD={fd_react!r} ≠ 0（默认遮罩 0 应恒等）")

    # accumulationAddedPerFrame raw FD：帧 2 前向含帧 1 历史；帧 1 结构零。
    added_f2_lo = results["added_f2_lo"]["reading"]["loss"]
    added_f2_hi = results["added_f2_hi"]["reading"]["loss"]
    fd_added_f2 = (added_f2_hi - added_f2_lo) / (2.0 * ADDED_H)
    added_f1_lo = results["added_f1_lo"]["reading"]["loss"]
    added_f1_hi = results["added_f1_hi"]["reading"]["loss"]
    fd_added_f1 = (added_f1_hi - added_f1_lo) / (2.0 * ADDED_H)
    added_raw = {
        "frame2_fd": fd_added_f2,
        "frame2_abs_loss_diff": abs(added_f2_hi - added_f2_lo),
        "frame2_note": "帧 2 raw loss 经帧 1 存下的 accumulation updated.y 有前向跨帧依赖；"
                       "K=1 history detach 的反向解析梯度恒 0（本夹具记录差值不掩盖）",
        "frame1_fd": fd_added_f1,
        "frame1_abs_loss_diff": abs(added_f1_hi - added_f1_lo),
        "frame1_bitwise_loss_equal": added_f1_lo == added_f1_hi,
        "frame1_note": "帧 1 首帧 reset（accumulation 清零）⟹ 当帧 mask.a/输出与 added 无关；"
                       "raw FD 应为 0（结构性零梯度正向前提）",
    }
    if abs(fd_added_f1) > 1e-12:
        raise CheckError(f"accumulationAddedPerFrame 帧 1 raw FD={fd_added_f1!r} ≠ 0")
    if abs(fd_added_f2) < 1e-7:
        raise CheckError(f"accumulationAddedPerFrame 帧 2 raw FD={fd_added_f2!r} 应非 0"
                         "（帧 1 前向跨帧历史证据丢失）")

    # minDisocclusionAccumulation：h=0.1 主档 + h=0.2 一致性 + h=0.05 噪声诊断。
    min_dis_specs = [
        ("h010", 0.1, ["md_m0533", "md_m0433", "md_m0233", "md_m0133"], MIN_DIS_REL_TOL),
        ("h020", 0.2, ["md_m0733", "md_m0533", "md_m0133", "md_p0067"], MIN_DIS_REL_TOL),
        ("h005_diag", 0.05, ["md_m0433", "md_m0383", "md_m0283", "md_m0233"], None),
    ]
    min_dis_results = {}
    min_dis_errors: list[str] = []
    for name, h, tags, rel_tol in min_dis_specs:
        errs, summ = min_dis_stencil(results, "shade_1", h, tags, rel_tol)
        summ["name"] = name
        min_dis_results[name] = summ
        min_dis_errors.extend(f"{name}: {e}" for e in errs)

    # 量化噪声证据：输出 rgba16 差异统计（shading base2→+1.0 / minDis base→+0.1）。
    output_evidence = {
        "shading_shade2_to_shade3": output_diff_evidence(
            results["shade_2"]["run"], results["shade_3"]["run"]),
        "minDis_base_to_plus0.1": output_diff_evidence(
            results["shade_1"]["run"], results["md_m0233"]["run"]),
        "note": "upscale_out 是 rgba16（相对 LSB ~2^-11）；mask 为 rgba8（1/255）。"
                "loss 由量化后的 upscale_out 计算，故 4 阶 stencil 对 h 敏感（误差随 1/h 增大）。",
    }

    s_base = results["shade_1"]["run"]["shas"]
    s_dup = results["shade_1_dup"]["run"]["shas"]
    det = all(s_base[k] == s_dup[k] for k in READBACK_ATTACHMENTS)

    readings = {
        "width": WIDTH, "height": HEIGHT, "renderScale": RENDER_SCALE,
        "frameYaw": FRAME_YAW, "anchorFrame": ANCHOR_FRAME,
        "baseShadingChangeScale": {"base1": BASE_SHADING, "base2": BASE_SHADING_HI,
                                   "base3": BASE_SHADING_INDEP},
        "baseMinDisocclusionAccumulation": BASE_MIN_DISOCC,
        "runs": {tag: {"frame": r["anchor"], "key": r["key"], "value": r["value"],
                        "loss": r["reading"]["loss"],
                        "dparams": r["reading"]["dparams"],
                        "shas": r["run"]["shas"], "log": r["run"]["log"]}
                 for tag, r in results.items()},
        "shadingChangeScaleStencils": shading_results,
        "shadingMainStencils": [s["name"] for s in main_shading],
        "shadingFDCheck": {"pass": not shading_errors, "errors": shading_errors},
        "reactivenessStructural": react_raw,
        "accumulationAddedStructural": added_raw,
        "minDisocclusionStencils": min_dis_results,
        "minDisocclusion": {"pass": not min_dis_errors, "errors": min_dis_errors,
                            "note": "残差来源 = updateAccumulation 量化门 stop-grad + "
                                    "mask.a rgba8 截断/量化令 loss 分段常数；h=0.05 诊断档"
                                    "误差更大（如实记录，不换光滑代理）"},
        "outputQuantizationEvidence": output_evidence,
        "determinism": {"bitwise_sha_equal": det},
    }
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")
    for name, summ in shading_results.items():
        print(f"[training_lowres_grad_check] shading {name}: analytic={summ['gpu_grad']:.9g} "
              f"rawFD={summ['fd']:.9g} diff={summ['abs_diff']:.3g} "
              f"rel={summ['rel_diff']:.3g}")
    print(f"[training_lowres_grad_check] reactiveness: fd={fd_react:.3g} "
          f"bitwise_loss_equal={react_raw['bitwise_loss_equal']}")
    print(f"[training_lowres_grad_check] added: f2_fd={fd_added_f2:.3g} "
          f"f1_fd={fd_added_f1:.3g} f1_bitwise={added_raw['frame1_bitwise_loss_equal']}")
    for name, summ in min_dis_results.items():
        print(f"[training_lowres_grad_check] minDis {name}: analytic={summ['analytic']:.9g} "
              f"rawFD={summ['fd']:.9g} diff={summ['abs_diff']:.3g} "
              f"rel={summ['rel_diff']:.3g}")
    print(f"[training_lowres_grad_check] 确定性: bitwise={det}")
    if shading_errors:
        raise CheckError("；".join(shading_errors))
    if min_dis_errors:
        raise CheckError("；".join(min_dis_errors))
    if not det:
        raise CheckError("shade_1 / shade_1_dup 两跑附件 SHA256 非逐位一致")
    print(f"[training_lowres_grad_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


def selftest() -> int:
    # 阳性：自洽模型解析==FD。
    errs, _ = compare_fd(0.0123, 0.0123)
    if errs:
        raise CheckError(f"selftest 阳性被判红: {errs}")
    # 反锚 1/2：符号翻 / 零梯度。
    for g, what in ((-0.0123, "dL 符号翻"), (0.0, "零梯度")):
        errs, _ = compare_fd(g, 0.0123)
        if not errs:
            raise CheckError(f"selftest 反锚失败：{what} 没被判红")
    # 反锚 3/4/5：删新 pass / 漏新 partial。
    for missing_pass in ("training_accum_lr_adjoint", "training_reactivity_adjoint"):
        if not verify_state_passes([p for p in EXPECTED_TRAINING_PASSES
                                    if p != missing_pass]):
            raise CheckError(f"selftest 反锚失败：删 {missing_pass} 没被判红")
    if not verify_state_attachments([a for a in EXPECTED_TRAINING_ATTACHMENTS
                                     if a != "training_reactivity_partial"]):
        raise CheckError("selftest 反锚失败：漏 training_reactivity_partial 没被判红")
    if verify_state_passes(EXPECTED_TRAINING_PASSES) or verify_state_attachments(
            EXPECTED_TRAINING_ATTACHMENTS):
        raise CheckError("selftest 阳性状态被判红")
    # 反锚 6：固定顺序三段归约漏一块 / 逆序（f32 非结合）必判不等。
    rcas_v = [0.25, -0.125]
    accum_v = [0.5, 0.25, -0.75, 1.0]
    react = [0.125, -0.0625, 0.25, 0.5]
    ref_vel, ref_shading = reduce_partials_model(rcas_v, accum_v, react)
    _, missing_one = reduce_partials_model(rcas_v, accum_v, react[:-1])
    if not check_reduced_value(missing_one, ref_shading, "漏一块 reactivity partial"):
        raise CheckError("selftest 反锚失败：漏一块 reactivity partial 没被判不等")
    big = [16777216.0, 1.0, 1.0, 1.0, 1.0]
    _, ref_big = reduce_partials_model([0.0], [0.0], big)
    _, reversed_big = reduce_partials_model([0.0], [0.0], big, "react_reversed")
    if not check_reduced_value(reversed_big, ref_big, "reactivity 归约逆序"):
        raise CheckError("selftest 反锚失败：reactivity 归约顺序错没被判不等")
    # 反锚 7：seed 通道错位必判红（pass5 参数依赖段：shadingChangeScale 梯度应由
    # mask 的 shadingChange 通道（index 2）传入；若错位取 reactive 通道（index 0）则偏）。
    def shading_grad_from_seed(seed: list[float], raw_shading: float, scale: float) -> float:
        # 简化代理：∂max(dilateRaw*rs, saturate(raw*scale))/∂scale = raw when branch shading wins
        # 且未饱和；seed[2] 是该输出通道的 dL/d。
        out = raw_shading * scale
        if out <= 0.0 or out >= 1.0:
            return 0.0
        return seed[2] * raw_shading
    seed_ok = [0.0, 0.0, 0.7, 0.0]
    expected = shading_grad_from_seed(seed_ok, 0.3, 0.5)
    misaligned = shading_grad_from_seed([0.7, 0.0, 0.0, 0.0], 0.3, 0.5)
    if not check_reduced_value(misaligned, expected, "seed 通道错位"):
        raise CheckError("selftest 反锚失败：seed 通道错位没被判不等")
    if expected == 0.0:
        raise CheckError("selftest 阳性失败：shading 梯度代理不应为 0")
    # 阳性：LR 转置窗口覆盖 + 伴随恒等（含 2x、非整数比、maxRender 偏移、jitter 非 0）。
    configs = [
        ((8, 6), (16, 12), (8, 6), (0.0, 0.0)),
        ((8, 6), (16, 12), (8, 6), (0.37, -0.61)),
        ((5, 4), (13, 9), (6, 5), (0.2, -0.3)),
        ((6, 6), (9, 9), (8, 8), (-0.4, 0.25)),
    ]
    for render, upscale, max_render, jitter in configs:
        errs = transpose_window_covers(render, upscale, max_render, jitter)
        if errs:
            raise CheckError(f"selftest LR 窗口覆盖失败: {errs[0]}")
        errs = transpose_adjoint_identity_check(render, upscale, max_render, jitter)
        if errs:
            raise CheckError(f"selftest LR 伴随恒等失败: {errs[0]}")
    # 反锚 8：窗口缩小（margin=-2，实质少测一行）必须漏像素（证明窗口自检有牙）。
    if not transpose_window_covers((8, 6), (16, 12), (8, 6), (0.37, -0.61), margin=-2):
        raise CheckError("selftest 反锚失败：缩小窗口没被判漏像素")
    print("[training_lowres_grad_check] selftest PASS（阳性 4 + 反锚 8）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    try:
        if args.selftest:
            return selftest()
        OUT.mkdir(parents=True, exist_ok=True)
        return real_run()
    except (CheckError, OSError) as exc:
        print(f"[training_lowres_grad_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
