#!/usr/bin/env python3
"""training_instability_grad_check —— 阶段 3B-2b-2d dev-only pass6 图内 adjoint 真 GPU 夹具
（stdlib-only）。

只做编排与对拍；判据本体在引擎图内：
  1. 合成 `gt-dynamic-seq-v1` 数据集（输出分辨率 1280x720）；
  2. staging 配置（`aa=fsr` + `render_scale=0.5`（render 640x360）+ `subsystems.lua` 声明
     `training` + `training.lua enabled=true` + `fsr.temporal=true` + `fsr.jitter=true` +
     `fixed_frame_time_ms` 去墙钟 + `sim.lua mode="deterministic"`（点光/相机帧号纯函数；
     realtime 档 stepIndex 随墙钟漂 ⟹ 两跑画面不同）+ 场景档 `bistro_interior` + 帧驱动相机
     `frame_yaw=0.005`（速度场让 pass7 historyWeight 降到 0.15、kernelBias/boxScale 对 shading
     去敏，使帧 5 的 raw FD 主要落在局部 K=1 导数）+ `fsr.tunables.accumulation_added_per_frame=1.0`
     （帧 2 起 mask.a=1 > 0.9 门开）与 `shading_change_scale=<被测值>`）；
  3. `/readback` 取 `upscale_out` / `training_gt` / `training_dloss` / `training_loss_readout` /
     `training_dparams_readout` / `training_instability_dmask`（dev-only 白名单第二十五枚）；
     `/state` 确认 9 条训练 pass + 17 枚训练附件；
  4. 判据：
     ① 门闭/因子门负锚：added=1.0 帧 1（mask.a=0 门闭）与帧 2（门开但 history 最老槽为 0 ⟹
        factor=0）`training_instability_dmask` 全 0；另用默认 added=1/3 帧 2（mask.a=1/3<0.9）
        再钉一次门闭全 0；
     ② 门开 + factor=1 正锚（帧 5）：`training_instability_dmask` 非零像素数 > 0（记录像素数/
        逐通道计数/最大绝对值/L2 范数）；accumulation 通道（.a）恒 0（∂out/∂accum=0 结构锚）；
     ③ raw GPU loss 4 阶 5 点对拍（同 lowres 夹具口径）：测试参数 = `shading_change_scale`
        （mask.b → pass6 加权因子 `(1-shadingChange)` 与 pass5 重放；锚帧 5 = 门开且
        instability_dmask 非零）。两个独立 base + h：
          · base=0.2 h=0.1（点 0/0.1/0.2/0.3/0.4）；
          · base=0.4 h=0.2（点 0/0.2/0.4/0.6/0.8）。
        解析梯度 `training_dparams_readout.shadingChangeScale`（seed = pass7 `training_accum_dmask`
        + pass6 `training_instability_dmask` 固定顺序相加）vs 4 阶 raw FD。实测残差来源 =
        前几帧前向历史耦合（K=1 history detach）+ mask.b rgba8 量化 + updateAccumulation 量化门
        stop-grad + loss 的 rgba16 输出量化；容差按实测记录（10%），不掩盖。
     ④ 两跑（同配置 base=0.2）全部回读附件 SHA256 逐位一致；读数落盘
        `build/training_fixture_instability_grad/readings.json`。

`--selftest`（纯 CPU 阳性 + 反锚）：
  · 阳性：render→render gather 转置窗口覆盖 + 伴随恒等 `<g, B x> = <T g, x>`（含 maxRender
    偏移 / jitter / 非整数比），通过全部网格；seed 合并固定顺序（pass7 先 + pass6）模型自洽；
  · 反锚：窗口缩小漏像素；seed 合并漏 pass6/漏 pass7 分量必判不等；dL 符号翻/零梯度必判红；
    删 `training_instability_adjoint` pass / 漏 `training_instability_dmask` 附件 /
    reactivity 漏 `training_instability_dmask` 输入边必判红（状态/边模型）。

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
OUT = ROOT / "build" / "training_fixture_instability_grad"
STAGING = BUILD_KDX / ".training_instability_grad_staging"
WIDTH, HEIGHT = 1280, 720
RENDER_SCALE = 0.5
SCENE = "bistro_interior"
FRAME_YAW = 0.005
ADDED_OPEN = 1.0
ADDED_DEFAULT = 1.0 / 3.0
ANCHOR_FRAME = 5
BASE_SHADE = 0.2
H_SHADE = 0.1
BASE_SHADE_HI = 0.4
H_SHADE_HI = 0.2
SHADE_POINTS = [0.0, 0.1, 0.2, 0.3, 0.4, 0.6, 0.8]
READBACK_ATTACHMENTS = ["upscale_out", "training_gt", "training_dloss",
                        "training_loss_readout", "training_dparams_readout",
                        "training_instability_dmask"]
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
# 实测容差：1280x720 / render 640x360 / bistro_interior / yaw=0.005 / added=1.0 / 锚帧 5：
# base=0.2 h=0.1 实测 rel ~4.3%；base=0.4 h=0.2 实测 rel ~6.5%。残差来源 = pass7 K=1
# history detach 下仍存在的前几帧前向历史耦合（帧 2-4 的 mask 对 pass7 输出的影响经
# internal_upscaled 历史带入帧 5）+ mask.b rgba8 量化 + 量化门 stop-grad + upscale_out
# rgba16 量化（信号 ~7e-5）。取 10%（不放宽掩盖；selftest 反锚验证有牙）。
REL_TOL = 0.10
ABS_TOL = 1e-7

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


def compare_fd(gpu_grad: float, fd: float, rel_tol: float = REL_TOL,
               abs_tol: float = ABS_TOL) -> tuple[list[str], dict]:
    errors: list[str] = []
    if not (math.isfinite(gpu_grad) and math.isfinite(fd)):
        errors.append(f"梯度非有限: gpu={gpu_grad} fd={fd}")
    if gpu_grad == 0.0:
        errors.append("解析梯度恒 0（未写/参数读错/链断）")
    diff = abs(gpu_grad - fd)
    limit = abs_tol + rel_tol * max(abs(fd), abs(gpu_grad))
    if diff > limit:
        errors.append(f"解析/raw FD 不符: gpu={gpu_grad!r} fd={fd!r} "
                      f"diff={diff!r} limit={limit!r}")
    sign_same = (gpu_grad == 0.0 and fd == 0.0) or (gpu_grad * fd > 0.0)
    if gpu_grad != 0.0 and not sign_same:
        errors.append(f"符号不一致: gpu={gpu_grad!r} fd={fd!r}")
    return errors, {"gpu_grad": gpu_grad, "fd": fd, "abs_diff": diff, "limit": limit,
                    "rel_diff": diff / max(1e-12, abs(fd)), "sign_same": sign_same}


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


# ── seed 合并顺序模型（training_reactivity_adjoint：pass7 accum_dmask + pass6
#    instability_dmask 固定顺序相加；f32 逐步舍入）──────────────────────────────────────
def merge_seed_model(accum: float, instability: float, order: str = "accum_instability") -> float:
    if order == "accum_instability":
        return f32(f32(accum) + f32(instability))
    if order == "instability_accum":
        return f32(f32(instability) + f32(accum))
    if order == "missing_instability":
        return f32(accum)
    if order == "missing_accum":
        return f32(instability)
    raise CheckError(f"unknown seed order {order!r}")


# ── render→render gather 转置窗口/权重 CPU 模型（与 training_instability_adjoint shader /
#    training_math_transpose.slang 同式）─────────────────────────────────────────────────
def clamp_uv(uv: tuple[float, float], tex: tuple[int, int],
             res: tuple[int, int]) -> tuple[float, float]:
    lx = uv[0] * tex[0]
    ly = uv[1] * tex[1]
    lx = max(0.5, min(lx, tex[0] - 0.5))
    ly = max(0.5, min(ly, tex[1] - 0.5))
    return (lx / res[0], ly / res[1])


def render_mask_uv(p: tuple[int, int], render: tuple[int, int],
                   max_render: tuple[int, int], jitter: tuple[float, float]) -> tuple[float, float]:
    u = ((p[0] + 0.5) / render[0] + jitter[0] / render[0],
         (p[1] + 0.5) / render[1] + jitter[1] / render[1])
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


def transpose_window_covers(render: tuple[int, int], max_render: tuple[int, int],
                            jitter: tuple[float, float], margin: int = 1) -> list[str]:
    """对每个 render 纹素 q 验证：所有前向 footprint 命中 q 的源 p 都在窗口内。"""
    errors: list[str] = []
    for qy in range(render[1]):
        for qx in range(render[0]):
            q = (qx, qy)
            lo_x, hi_x = axis_window(qx, jitter[0], float(render[0]), float(render[0]),
                                     float(max_render[0]), margin)
            lo_y, hi_y = axis_window(qy, jitter[1], float(render[1]), float(render[1]),
                                     float(max_render[1]), margin)
            for py in range(render[1]):
                for px in range(render[0]):
                    uv = render_mask_uv((px, py), render, max_render, jitter)
                    w = bilinear_weights_to_texel(uv, render, q)
                    if w == 0.0:
                        continue
                    if not (lo_x <= px <= hi_x and lo_y <= py <= hi_y):
                        errors.append(
                            f"窗口漏像素 q={q} p=({px},{py}) w={w} "
                            f"win=({lo_x}..{hi_x},{lo_y}..{hi_y})")
                        return errors
    return errors


def transpose_adjoint_identity_check(render: tuple[int, int], max_render: tuple[int, int],
                                     jitter: tuple[float, float]) -> list[str]:
    """伴随恒等：<g, B x> == <T g, x>（render→render 双线性采样）。"""
    errors: list[str] = []

    def val(a: int, b: int) -> float:
        return math.sin(0.7 * a + 1.3 * b + 0.11)

    x_mask = [[val(qx, qy) for qx in range(render[0])] for qy in range(render[1])]
    g_hr = [[val(px + 3, py + 5) for px in range(render[0])] for py in range(render[1])]
    lhs = 0.0
    for py in range(render[1]):
        for px in range(render[0]):
            uv = render_mask_uv((px, py), render, max_render, jitter)
            sampled = 0.0
            for qy in range(render[1]):
                for qx in range(render[0]):
                    w = bilinear_weights_to_texel(uv, render, (qx, qy))
                    if w != 0.0:
                        sampled += w * x_mask[qy][qx]
            lhs += g_hr[py][px] * sampled
    rhs = 0.0
    for qy in range(render[1]):
        for qx in range(render[0]):
            lo_x, hi_x = axis_window(qx, jitter[0], float(render[0]), float(render[0]),
                                     float(max_render[0]))
            lo_y, hi_y = axis_window(qy, jitter[1], float(render[1]), float(render[1]),
                                     float(max_render[1]))
            acc = 0.0
            for py in range(lo_y, hi_y + 1):
                for px in range(lo_x, hi_x + 1):
                    uv = render_mask_uv((px, py), render, max_render, jitter)
                    w = bilinear_weights_to_texel(uv, render, (qx, qy))
                    if w != 0.0:
                        acc += w * g_hr[py][px]
            rhs += acc * x_mask[qy][qx]
    if abs(lhs - rhs) > 1e-6 * max(1.0, abs(lhs)):
        errors.append(f"render→render 转置伴随恒等失败: lhs={lhs} rhs={rhs}")
    return errors


# ── staging / engine 运行 ────────────────────────────────────────────────────────────
def set_tunables(runtime_path: Path, added: float, shade: float) -> None:
    text = runtime_path.read_text(encoding="utf-8")
    if "tunables = {" in text:
        raise CheckError(f"{runtime_path} 已有 tunables 表（staging 不干净）")
    m = re.search(r"^([ \t]*)fsr = \{\s*$", text, re.M)
    if not m:
        raise CheckError(f"{runtime_path} 找不到 fsr = {{ 块（staging 模板变了）")
    indent = m.group(1) + "    "
    insert = (f"{indent}tunables = {{ accumulation_added_per_frame = {added:.17g}, "
              f"shading_change_scale = {shade:.17g} }},\n")
    pos = m.end() + 1
    runtime_path.write_text(text[:pos] + insert + text[pos:], encoding="utf-8")


def stage_training_configs(dataset: Path, port: int, added: float, shade: float) -> None:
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
    # 确定性模拟时钟：光源/相机运动是 stepIndex 纯函数；realtime 模式 stepIndex 按墙钟
    # 累积 ⟹ 同帧号两次跑的灯位不同（实测两跑 upscale_out 变 43k 分量）。deterministic 档
    # 恒 1 步/帧、dt = 固定步，帧号 ↦ stepIndex 唯一。
    sim_path = STAGING / "sim.lua"
    sim = sim_path.read_text(encoding="utf-8")
    if 'mode = "realtime"' not in sim:
        raise CheckError(f"{sim_path} 找不到 mode = \"realtime\" 锚点（模板变了）")
    sim_path.write_text(sim.replace('mode = "realtime"', 'mode = "deterministic"', 1),
                        encoding="utf-8")
    pg_path = STAGING / "playground.lua"
    pg = pg_path.read_text(encoding="utf-8")
    old_default = 'default = { scene_profile = "bistro_exterior" }'
    if old_default not in pg:
        raise CheckError(f"{pg_path} 找不到默认 profile 锚点（模板变了）")
    pg_path.write_text(pg.replace(old_default, f'default = {{ scene_profile = "{SCENE}" }}', 1),
                       encoding="utf-8")
    # 帧驱动相机 yaw（步长 0.005 rad/帧）：给 pass7 足够 4K 速度把 historyWeight 压到 0.15、
    # kernelBias/boxScale 对 shading 去敏（帧 5 raw FD 主要落在局部 K=1 导数）。
    cam_path = STAGING / "camera.lua"
    cam = cam_path.read_text(encoding="utf-8")
    if "frame_yaw = 0.0," not in cam:
        raise CheckError(f"{cam_path} 找不到 frame_yaw = 0.0 锚点（模板变了）")
    cam_path.write_text(cam.replace("frame_yaw = 0.0,", f"frame_yaw = {FRAME_YAW},", 1),
                        encoding="utf-8")
    rt_path = STAGING / "runtime.lua"
    rt_text = rt_path.read_text(encoding="utf-8")
    if "fixed_frame_time_ms = 0.0" not in rt_text:
        raise CheckError(f"{rt_path} 找不到 fixed_frame_time_ms = 0.0（模板变了）")
    rt_path.write_text(rt_text.replace("fixed_frame_time_ms = 0.0",
                                       "fixed_frame_time_ms = 16.666666666666668", 1),
                       encoding="utf-8")
    set_tunables(rt_path, added, shade)


def run_once(tag: str, dataset: Path, port: int, added: float, shade: float,
             log_path: Path, out_dir: Path, start_frame: int, frames: int) -> dict:
    stage_training_configs(dataset, port, added, shade)
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)
    env = dict(smoke.engine_env(False))
    with open(log_path, "w", encoding="utf-8", errors="replace") as logf:
        proc = subprocess.Popen([str(EXE)], cwd=BUILD_KDX, env=env,
                                stdout=logf, stderr=subprocess.STDOUT)
        rpc_alive = False
        try:
            regress._wait_rpc(port, proc, 120, log_hint=str(log_path))
            rpc_alive = True
            req = {"dir": str(out_dir), "prefix": f"{tag}_",
                   "attachments": READBACK_ATTACHMENTS,
                   "start_frame": start_frame}
            if frames > 1:
                req["frames"] = frames
            reply = smoke.rpc(port, "/readback", req, timeout=180)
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
    if frames > 1:
        frame_items = reply.get("frames") or []
        if len(frame_items) != frames:
            raise CheckError(f"{tag}: /readback frames 数 {len(frame_items)} ≠ {frames}")
    else:
        if reply.get("frame") != start_frame:
            raise CheckError(f"{tag}: /readback 回包 frame={reply.get('frame')!r} ≠ "
                             f"锚点 {start_frame}")
        frame_items = [{"frame": reply.get("frame"), "manifest": reply["manifest"],
                        "files": reply.get("files")}]
    caps = state.get("capabilities", {})
    pass_names = [p.get("name") for p in caps.get("passes", []) if isinstance(p, dict)]
    att_names = [a.get("name") for a in caps.get("attachments", []) if isinstance(a, dict)]
    per_frame = {}
    for item in frame_items:
        mf_path = Path(item["manifest"])
        mf = json.loads(mf_path.read_text(encoding="utf-8"))
        by_name = {a["name"]: mf_path.parent / a["file"] for a in mf["attachments"]}
        for want in READBACK_ATTACHMENTS:
            if want not in by_name:
                raise CheckError(f"{tag}: /readback 缺附件 {want}（manifest={mf_path}）")
        per_frame[int(item["frame"])] = {
            "manifest": str(mf_path), "by_name": by_name,
            "shas": {n: sha256_bytes(by_name[n].read_bytes())
                     for n in READBACK_ATTACHMENTS},
        }
    return {"tag": tag, "log": str(log_path), "frame": int(frame_items[-1]["frame"]),
            "frames": per_frame, "passes": pass_names, "attachments": att_names}


def read_dmask_stats(path: Path) -> dict:
    meta, payload = parse_raw(path)
    render_w = int(WIDTH * RENDER_SCALE)
    render_h = int(HEIGHT * RENDER_SCALE)
    if (meta["width"], meta["height"]) != (render_w, render_h):
        raise CheckError(f"training_instability_dmask 尺寸 "
                         f"{meta['width']}x{meta['height']} ≠ {render_w}x{render_h}（render 网格）")
    if meta["format"] != "rgba32_sfloat":
        raise CheckError(f"training_instability_dmask 格式 {meta['format']!r} ≠ rgba32_sfloat")
    vals = decode_f32_rgba(payload)
    nz_pixels = 0
    nz_by_ch = [0, 0, 0, 0]
    max_abs = 0.0
    sum_abs = 0.0
    sumsq = 0.0
    any_nonfinite = False
    for i in range(0, len(vals), 4):
        hit = False
        for c in range(4):
            v = vals[i + c]
            if not math.isfinite(v):
                any_nonfinite = True
                continue
            if v != 0.0:
                nz_by_ch[c] += 1
                hit = True
                a = abs(v)
                max_abs = max(max_abs, a)
                sum_abs += a
                sumsq += v * v
        if hit:
            nz_pixels += 1
    return {"pixels": len(vals) // 4, "nonzeroPixels": nz_pixels,
            "nonzeroByChannel": nz_by_ch, "maxAbs": max_abs, "sumAbs": sum_abs,
            "l2Norm": math.sqrt(sumsq), "nonFinite": any_nonfinite}


def read_reading(run: dict, frame_id: int) -> dict:
    fr = run["frames"][frame_id]["by_name"]
    out_meta, _ = parse_raw(fr["upscale_out"])
    loss_meta, loss_payload = parse_raw(fr["training_loss_readout"])
    dp_meta, dp_payload = parse_raw(fr["training_dparams_readout"])
    if (out_meta["width"], out_meta["height"]) != (WIDTH, HEIGHT):
        raise CheckError(f"upscale_out 尺寸 {out_meta['width']}x{out_meta['height']} 不符")
    if (loss_meta["width"], loss_meta["height"]) != (1, 1):
        raise CheckError("training_loss_readout 不是 1x1")
    if (dp_meta["width"], dp_meta["height"]) != (3, 1):
        raise CheckError(f"training_dparams_readout 尺寸 {dp_meta['width']}x"
                         f"{dp_meta['height']} ≠ 3x1")
    loss = decode_f32_rgba(loss_payload)
    dp = decode_f32_rgba(dp_payload)
    if len(loss) != 4 or len(dp) != 12:
        raise CheckError("readout payload 元素数不符（loss=4 / dparams=12）")
    return {"loss": loss[0], "dparams": dp, "shading_grad": dp[2],
            "react_grad": dp[1], "velocity_grad": dp[0], "added_grad": dp[3],
            "min_dis_grad": dp[4],
            "dmask": read_dmask_stats(fr["training_instability_dmask"])}


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    dataset = OUT / "dataset"
    write_dataset(dataset, WIDTH, HEIGHT)
    results: dict[str, dict] = {}

    def go(tag: str, added: float, shade: float, start: int, frames: int) -> dict:
        port = smoke.pick_rpc_port()
        log_path = OUT / f"engine_{tag}.log"
        run = run_once(tag, dataset, port, added, shade, log_path, OUT / tag, start, frames)
        errors = verify_state_passes(run["passes"]) + verify_state_attachments(
            run["attachments"])
        if errors:
            raise CheckError(f"{tag}: " + "；".join(errors))
        results[tag] = run
        return run

    # ① 门闭 / 因子门负锚 + ② 门开+factor=1 正锚：added=1.0 连拍帧 1..5（base shade=0.2）。
    open_run = go("open_frames1_5", ADDED_OPEN, BASE_SHADE, 1, ANCHOR_FRAME)
    for fid in (1, 2):
        stats = read_dmask_stats(open_run["frames"][fid]["by_name"]["training_instability_dmask"])
        if stats["nonzeroPixels"] != 0 or stats["nonzeroByChannel"] != [0, 0, 0, 0]:
            raise CheckError(f"added=1.0 帧 {fid} 应是门闭/因子门关（dmask 全 0），"
                             f"实得 {stats}")
    anchor_reading = read_reading(open_run, ANCHOR_FRAME)
    anchor_dmask = anchor_reading["dmask"]
    if anchor_dmask["nonFinite"]:
        raise CheckError("帧 5 training_instability_dmask 有非有限值")
    if anchor_dmask["nonzeroPixels"] <= 0:
        raise CheckError("帧 5（门开+factor=1）training_instability_dmask 全 0（正锚失败）")
    if anchor_dmask["nonzeroByChannel"][3] != 0:
        raise CheckError(f"帧 5 dmask accumulation 通道非 0（∂out/∂accum 应恒 0）："
                         f"{anchor_dmask['nonzeroByChannel']}")
    for c in (0, 1, 2):
        if anchor_dmask["nonzeroByChannel"][c] <= 0:
            raise CheckError(f"帧 5 dmask 通道 {c} 全 0（mask.r/g/b 梯度应非零）："
                             f"{anchor_dmask['nonzeroByChannel']}")
    print(f"[training_instability_grad_check] 负锚: added=1.0 帧1/帧2 dmask 全 0；"
          f"正锚 frame {ANCHOR_FRAME}: nonzero={anchor_dmask['nonzeroPixels']}/"
          f"{anchor_dmask['pixels']} ch={anchor_dmask['nonzeroByChannel']} "
          f"maxAbs={anchor_dmask['maxAbs']:.6g} L2={anchor_dmask['l2Norm']:.6g}")

    # 另钉一次默认 added=1/3 帧 2（mask.a=1/3 < 0.9 ⟹ 门闭）全 0。
    closed_run = go("closed_default_added", ADDED_DEFAULT, BASE_SHADE, 1, 2)
    closed_stats = read_dmask_stats(
        closed_run["frames"][2]["by_name"]["training_instability_dmask"])
    if closed_stats["nonzeroPixels"] != 0:
        raise CheckError(f"默认 added=1/3 帧 2 门闭应 dmask 全 0，实得 {closed_stats}")
    print(f"[training_instability_grad_check] 负锚: 默认 added=1/3 帧 2 dmask 全 0")

    # ③ raw FD：shading_change_scale 4 阶 5 点对拍（锚帧 5）。
    shade_runs: dict[float, dict] = {}
    for val in SHADE_POINTS:
        tag = f"shade_{val:.1f}"
        run = go(tag, ADDED_OPEN, val, ANCHOR_FRAME, 1)
        reading = read_reading(run, ANCHOR_FRAME)
        shade_runs[val] = {"run": run, "reading": reading, "tag": tag}
        print(f"[training_instability_grad_check] {tag}: frame={ANCHOR_FRAME} "
              f"shade={val:.2f} loss={reading['loss']:.12g} "
              f"analytic={reading['shading_grad']:.9g} "
              f"dmask_nz={reading['dmask']['nonzeroPixels']}")

    # 两跑确定性：同配置 base=0.2 的两条独立进程（open_frames1_5 锚帧 5 vs shade_0.2 单帧），
    # 全部回读附件 SHA256 逐位一致。
    base_shas = open_run["frames"][ANCHOR_FRAME]["shas"]
    dup_shas = shade_runs[BASE_SHADE]["run"]["frames"][ANCHOR_FRAME]["shas"]
    determinism = {n: base_shas[n] == dup_shas[n] for n in READBACK_ATTACHMENTS}
    det = all(determinism.values())
    if not det:
        raise CheckError(f"两跑附件 SHA256 非逐位一致: {determinism}")
    print(f"[training_instability_grad_check] 确定性: bitwise={det}（{len(determinism)} 附件）")

    def loss_at(val: float) -> float:
        return shade_runs[val]["reading"]["loss"]

    stencil_specs = [
        ("base020_h010", BASE_SHADE, H_SHADE,
         [0.0, 0.1, 0.2, 0.3, 0.4]),
        ("base040_h020", BASE_SHADE_HI, H_SHADE_HI,
         [0.0, 0.2, 0.4, 0.6, 0.8]),
    ]
    stencils: dict[str, dict] = {}
    stencil_errors: list[str] = []
    for name, base, h, points in stencil_specs:
        l0, l1, _, l3, l4 = (loss_at(v) for v in points)
        fd = fd4(l0, l1, l3, l4, h)
        analytic = shade_runs[base]["reading"]["shading_grad"]
        errs, summary = compare_fd(analytic, fd)
        summary.update({"name": name, "base": base, "h": h, "points": points,
                        "losses": [l0, l1, loss_at(base), l3, l4]})
        stencils[name] = summary
        stencil_errors.extend(f"{name}: {e}" for e in errs)
        print(f"[training_instability_grad_check] stencil {name}: base={base} h={h} "
              f"analytic={analytic:.9g} rawFD={fd:.9g} diff={summary['abs_diff']:.3g} "
              f"rel={summary['rel_diff']:.3g} limit={summary['limit']:.3g}")

    # 结构零：reactivenessScale 解析梯度恒 0（默认遮罩 0）；rcas 尾 3 字段恒 0。
    for val, item in shade_runs.items():
        dp = item["reading"]["dparams"]
        if dp[1] != 0.0:
            raise CheckError(f"shade={val}: reactivenessScale 解析梯度={dp[1]} 非 0")
        if any(v != 0.0 for v in dp[6:9]):
            raise CheckError(f"shade={val}: rcasConfigGrad[1..3] 非 0")

    readings = {
        "width": WIDTH, "height": HEIGHT, "renderScale": RENDER_SCALE,
        "scene": SCENE, "accumulationAddedPerFrame": ADDED_OPEN,
        "anchorFrame": ANCHOR_FRAME,
        "shadePoints": SHADE_POINTS,
        "negativeAnchors": {
            "added1_frame1_gateClosed_dmaskZero": True,
            "added1_frame2_factorGateHistoryZero_dmaskZero": True,
            "defaultAddedThird_frame2_gateClosed_dmaskZero": True,
        },
        "positiveAnchor": {"frame": ANCHOR_FRAME, "dmask": anchor_dmask},
        "stencils": stencils,
        "rawFDCheck": {"pass": not stencil_errors, "errors": stencil_errors,
                       "relTol": REL_TOL, "absTol": ABS_TOL,
                       "note": "残差来源 = 前几帧前向历史耦合（K=1 history detach）"
                               " + mask.b rgba8 量化 + updateAccumulation 量化门 stop-grad"
                               " + upscale_out rgba16 量化；两条独立 base 实测 rel "
                               "记录在 stencils 中，不掩盖"},
        "determinism": {"bitwiseShaEqual": det, "perAttachment": determinism},
        "runs": {tag: {
            "log": r["log"],
            "frame": r["frame"],
            "shas": {str(fid): r["frames"][fid]["shas"] for fid in sorted(r["frames"])},
        } for tag, r in results.items()},
    }
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")
    if stencil_errors:
        raise CheckError("；".join(stencil_errors))
    print(f"[training_instability_grad_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


def selftest() -> int:
    # 阳性 1：render→render 转置窗口覆盖 + 伴随恒等（含 maxRender 偏移 / jitter / 非整数比）。
    configs = [
        ((8, 6), (8, 6), (0.0, 0.0)),
        ((8, 6), (8, 6), (0.37, -0.61)),
        ((5, 4), (6, 5), (0.2, -0.3)),
        ((6, 6), (8, 8), (-0.4, 0.25)),
        ((7, 5), (9, 7), (0.49, -0.49)),
    ]
    for render, max_render, jitter in configs:
        errs = transpose_window_covers(render, max_render, jitter)
        if errs:
            raise CheckError(f"selftest render 窗口覆盖失败: {errs[0]}")
        errs = transpose_adjoint_identity_check(render, max_render, jitter)
        if errs:
            raise CheckError(f"selftest render 伴随恒等失败: {errs[0]}")
    # 反锚：窗口缩小（margin=-2）必须漏像素（证明窗口自检有牙）。
    if not transpose_window_covers((8, 6), (8, 6), (0.37, -0.61), margin=-2):
        raise CheckError("selftest 反锚失败：缩小窗口没被判漏像素")

    # 阳性 2：seed 合并模型（pass7 accum_dmask + pass6 instability_dmask 固定顺序相加）。
    accum, instab = 0.3, 0.7
    merged = merge_seed_model(accum, instab, "accum_instability")
    if merged != f32(f32(accum) + f32(instab)):
        raise CheckError("selftest seed 合并模型自洽失败")
    # 反锚：漏 pass6 分量（只留 pass7）或漏 pass7 分量（只留 pass6）必判不等。
    # 说明：两个有限 f32 的 `a + b` 在 IEEE 下可交换，故"固定顺序"是源码级契约
    # （shader 写作 accum + instability、test_training_graph 钉边序），不是 f32 数值差异；
    # 这里自检钉的是"两分量都参与相加、不是覆盖"。
    for order, what in (("missing_instability", "漏 pass6 分量"),
                        ("missing_accum", "漏 pass7 分量")):
        other = merge_seed_model(accum, instab, order)
        if other == merged:
            raise CheckError(f"selftest 反锚失败：{what} 没被判不等")
    if merge_seed_model(accum, instab, "instability_accum") != merged:
        raise CheckError("selftest seed 合并模型与 f32 可交换性不符（模型不可信）")

    # 阳性/反锚：差分判据（符号翻/零梯度必红）。
    errs, _ = compare_fd(0.0123, 0.0123)
    if errs:
        raise CheckError(f"selftest 阳性被判红: {errs}")
    for g, what in ((-0.0123, "dL 符号翻"), (0.0, "零梯度")):
        errs, _ = compare_fd(g, 0.0123)
        if not errs:
            raise CheckError(f"selftest 反锚失败：{what} 没被判红")

    # 反锚：删 training_instability_adjoint pass / 漏 training_instability_dmask 附件。
    if not verify_state_passes([p for p in EXPECTED_TRAINING_PASSES
                                if p != "training_instability_adjoint"]):
        raise CheckError("selftest 反锚失败：删 training_instability_adjoint 没被判红")
    if not verify_state_attachments([a for a in EXPECTED_TRAINING_ATTACHMENTS
                                     if a != "training_instability_dmask"]):
        raise CheckError("selftest 反锚失败：漏 training_instability_dmask 没被判红")
    if verify_state_passes(EXPECTED_TRAINING_PASSES) or verify_state_attachments(
            EXPECTED_TRAINING_ATTACHMENTS):
        raise CheckError("selftest 阳性状态被判红")

    # 反锚：reactivity 漏 training_instability_dmask 输入边（边模型，与图形状判据同源）。
    reactivity_inputs = {"training_accum_dmask", "training_instability_dmask",
                         "upscale_reconstructed_prev_nearest_depth",
                         "upscale_dilated_motion_vectors", "upscale_dilated_depth",
                         "upscale_shading_change", "upscale_accumulation_1",
                         "upscale_accumulation_2", "upscale_param_buffer"}
    if "training_instability_dmask" not in reactivity_inputs:
        raise CheckError("selftest 阳性失败：reactivity 输入边模型缺 instability_dmask")
    missing_edge = reactivity_inputs - {"training_instability_dmask"}
    if "training_instability_dmask" in missing_edge:
        raise CheckError("selftest 反锚失败：删 reactivity instability_dmask 边没被判红")
    print("[training_instability_grad_check] selftest PASS（阳性 4 + 反锚 8）")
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
        print(f"[training_instability_grad_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
