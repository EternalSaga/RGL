#!/usr/bin/env python3
"""training_accum_grad_check —— 阶段 3B-2b-2b dev-only pass7 adjoint 真 GPU 夹具（stdlib-only）。

只做编排与对拍；判据本体在引擎图内：
  1. 合成一个 `gt-dynamic-seq-v1` 数据集（输出分辨率 320x180、`rgba32_sfloat` KDXRAW01 GT）；
  2. staging 配置（`configs/` 基准 + `aa=fsr` + `subsystems.lua` 声明 `training` +
     `training.lua enabled=true` + `fsr.temporal=true` + 帧驱动相机 `frame_yaw=0.0002`
     （速度场落在线性区）+ `fixed_frame_time_ms` 去墙钟；`/readback` 用绝对帧锚
     `start_frame=2`（K=1：帧 1 是 reset 帧，帧 2 首个 velocityFactor 生效帧且历史与它
     无关），并在 staging `runtime.lua` 的 `fsr.tunables` 表里**直写** `velocity_factor`
     （base + 4 阶 5 点：0.3/0.4/0.5/0.6/0.7，h=0.1；避开默认 1.0 边界；不使用不支持的
     嵌套 `--set`）；
  3. `/readback` 取同帧 `upscale_out` / `training_gt` / `training_dloss` /
     `training_loss_readout` / `training_dparams_readout`，`/state` 确认图里有 9 条训练
     pass 与 17 枚训练附件（删 accum adjoint / 归约 = 这里点名失败）；
  4. GPU 解析梯度 = `training_dparams_readout.velocityFactor`（`dL/d(velocityFactor)`；
     `training_accum_adjoint` 写块部分和 → `training_dparams_reduce` 固定顺序归约）；
  5. **主判据 = raw GPU forward loss 4 阶中心差分**：dL/dvelocityFactor（解析）vs
     `(-L(0.7)+8L(0.6)-8L(0.4)+L(0.3))/(12*0.1)`（5 点各一次真跑）。记录 abs/rel；
     容差按实测定（与 rcas 夹具同口径）；符号/量级不符直接 FAIL 报数，不硬调容差；
  6. base 档独立进程再跑一遍，核对全部附件逐位一致：读数与日志落盘
     `build/training_fixture_accum_grad/`。
  7. 其他字段检查：结构性零 = reactivenessScale（默认 0 反应性遮罩）/
     accumulationAddedPerFrame（K=1 仅进下帧 updated.y）；shadingChangeScale /
     minDisocclusionAccumulation 允许非零但必须有限（新 pass5 adjoint 已接入，不设脆弱零假设）；
     rcasConfigGrad[1..3] = 0（rcasConfigGrad[0] 由 rcas adjoint 正常给出，本夹具不重复其
     判据）；两跑逐位确定性。

`--selftest`：纯 CPU 反锚自检（dL 符号翻 / 零梯度 / 状态删 accum adjoint / 状态漏
training_accum_partial / 固定顺序归约漏一块 partial / 归约顺序错 必判红；阳性判绿），
不需要 GPU，毫秒级。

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
OUT = ROOT / "build" / "training_fixture_accum_grad"
STAGING = BUILD_KDX / ".training_accum_grad_staging"
WIDTH, HEIGHT = 320, 180
BASE_VELOCITY = 0.5
STENCIL_H = 0.1
# 绝对帧号锚：K=1 对拍必须钉在「当前帧是首个 velocityFactor 生效帧、且历史来自
# 与 velocityFactor 无关的 reset 帧」= 产物帧 2（帧 1 是首帧 reset：pass 5 的
# accumulation 被清零使 pass 7 的 fAccumulation=0 ⟹ velocityFactor 梯度恒 0；帧 2
# 累积门打开且历史来自帧 1，帧 1 输出与 velocityFactor 无关 ⟹ raw FD = 局部 K=1 导数）。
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
# 实测判据：4 阶 5 点消曲率 + 大 h 压 rgba16 量化噪声；实测相对残差 ~2.6%
# （abs ~1.01e-5，来源 = upscale_out rgba16 量化 + rcas 近似倒数代理 ~1% + 小信号），
# 取 5% 留余量（符号/量级不符会远超此限；selftest 反锚验证）。
REL_TOL = 0.05
ABS_TOL = 1e-6

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402


class CheckError(RuntimeError):
    pass


def sha256_bytes(data: bytes) -> str:
    import hashlib
    return hashlib.sha256(data).hexdigest()


def f32(value: float) -> float:
    """按 float32 舍入（固定顺序归约反锚模型用）。"""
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


def compare_fd(gpu_grad_velocity: float, fd: float,
               rel_tol: float = REL_TOL, abs_tol: float = ABS_TOL) -> tuple[list[str], dict]:
    """纯判据（真跑与 selftest 共用）：解析梯度 vs raw GPU loss 差分值 fd。"""
    errors: list[str] = []
    if not (math.isfinite(gpu_grad_velocity) and math.isfinite(fd)):
        errors.append(f"梯度非有限: gpu={gpu_grad_velocity} fd={fd}")
    if gpu_grad_velocity == 0.0:
        errors.append("velocityFactor 梯度恒 0（accum adjoint 未写/参数读错）")
    diff = abs(gpu_grad_velocity - fd)
    limit = abs_tol + rel_tol * max(abs(fd), abs(gpu_grad_velocity))
    if diff > limit:
        errors.append(f"dL/dvelocityFactor 不符: gpu={gpu_grad_velocity!r} fd={fd!r} "
                      f"diff={diff!r} limit={limit!r}")
    return errors, {"gpu_dL_dvelocityFactor": gpu_grad_velocity,
                    "fd_dL_dvelocityFactor": fd, "abs_diff": diff, "limit": limit,
                    "rel_diff": diff / max(1e-12, abs(fd))}


def verify_state_passes(pass_names: list[str]) -> list[str]:
    errors = []
    for want in EXPECTED_TRAINING_PASSES:
        if want not in pass_names:
            errors.append(f"/state 图里缺训练 pass '{want}'（删 adjoint/归约 = 这里红）")
    return errors


def verify_state_attachments(att_names: list[str]) -> list[str]:
    errors = []
    for want in EXPECTED_TRAINING_ATTACHMENTS:
        if want not in att_names:
            errors.append(f"/state 能力段缺训练附件 '{want}'（漏 partial = 这里红）")
    return errors


# ── 固定顺序归约反锚模型（与 training_dparams_reduce.comp.slang 同序：先 rcas 全块，
#    再 accum 全块，最后相加；全部 f32 逐步舍入）────────────────────────────────────
def fixed_order_sum(values: list[float]) -> float:
    acc = 0.0
    for v in values:
        acc = f32(acc + f32(v))
    return acc


def reduce_partials_model(rcas_velocity_blocks: list[float],
                          accum_velocity_blocks: list[float],
                          order: str = "rcas_then_accum") -> float:
    if order == "rcas_then_accum":
        return f32(fixed_order_sum(rcas_velocity_blocks)
                   + fixed_order_sum(accum_velocity_blocks))
    if order == "accum_then_rcas":
        return f32(fixed_order_sum(accum_velocity_blocks)
                   + fixed_order_sum(rcas_velocity_blocks))
    raise CheckError(f"unknown order {order!r}")


def check_reduced_value(model_value: float, reference: float, what: str) -> list[str]:
    errors = []
    if f32(model_value) != f32(reference):
        errors.append(f"{what}: model={model_value!r} != reference={reference!r}")
    return errors


def insert_velocity_tunable(runtime_path: Path, velocity: float) -> None:
    """在 staging runtime.lua 的 fsr 块里直写 `tunables = { velocity_factor = ... }`。"""
    text = runtime_path.read_text(encoding="utf-8")
    if "tunables = {" in text:
        raise CheckError(f"{runtime_path} 已有 tunables 表（staging 不干净）")
    m = re.search(r"^([ \t]*)fsr = \{\s*$", text, re.M)
    if not m:
        raise CheckError(f"{runtime_path} 找不到 fsr = {{ 块（staging 模板变了）")
    indent = m.group(1) + "    "
    insert = f"{indent}tunables = {{ velocity_factor = {velocity:.17g} }},\n"
    pos = m.end() + 1
    runtime_path.write_text(text[:pos] + insert + text[pos:], encoding="utf-8")


def stage_training_configs(dataset: Path, port: int, velocity: float) -> None:
    smoke.STAGING = STAGING
    # 时域累积必须开：reset 档下 pass 5 的 accumulation 每帧清零 → pass 7 的
    # fAccumulation=0 → computeBaseAccumulationWeight 关于 velocityFactor 恒 0（实测梯
    # 度 0）。开 temporal 让累积进入线性区（非首帧/非 reset）。
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=None, aa="fsr",
                        fsr_temporal=True, fsr_jitter=False, rpc_port=port)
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
    # 速度激励：默认 bistro_exterior 静止（速度场 0 ⟹ velocityFactor 梯度恒 0）；刚体运动档
    # 依赖 sim stepIndex（墙钟步进，跨进程可能落不同步号 ⟹ 实测 loss 不逐位）。改用**帧号纯
    # 函数**的相机 `frame_yaw`（camera.lua：yaw = 基准 + frame_yaw × 帧号，与帧时长无关），
    # 且幅度压在 `saturate((4KVelocity * velocityFactor) / 0.5)` 线性区（0.2°/帧实测 4K 速度
    # ~7.7 全饱和 ⟹ 梯度 0；这里取 0.0002 rad/帧 ≈ 4K 速度 ~0.44）。
    cam_path = STAGING / "camera.lua"
    cam = cam_path.read_text(encoding="utf-8")
    if "frame_yaw = 0.0," not in cam:
        raise CheckError(f"{cam_path} 找不到 frame_yaw = 0.0 锚点（模板变了）")
    cam_path.write_text(cam.replace("frame_yaw = 0.0,", "frame_yaw = 0.0002,", 1),
                        encoding="utf-8")
    # 时域档消除墙钟：固定 frameTimeDelta（否则跨进程 auto-exposure 平滑可能漂）。
    rt_path = STAGING / "runtime.lua"
    rt_text = rt_path.read_text(encoding="utf-8")
    if "fixed_frame_time_ms = 0.0" not in rt_text:
        raise CheckError(f"{rt_path} 找不到 fixed_frame_time_ms = 0.0（模板变了）")
    rt_path.write_text(rt_text.replace("fixed_frame_time_ms = 0.0",
                                       "fixed_frame_time_ms = 16.666666666666668", 1),
                       encoding="utf-8")
    insert_velocity_tunable(rt_path, velocity)


def run_once(tag: str, dataset: Path, port: int, log_path: Path, out_dir: Path,
             velocity: float) -> dict:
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
            # 运动场景 + 帧号驱动运动 ⟹ 用绝对帧号锚钉死产物帧（同 `gt_dynamic_seq` 做法）；
            # 不钉帧号会让各进程落到不同帧（实测 frame 9 vs 10）⟹ loss 变化混进 FS 差分。
            reply = smoke.rpc(port, "/readback",
                              {"dir": str(out_dir), "prefix": "ac_",
                               "attachments": READBACK_ATTACHMENTS,
                               "start_frame": ANCHOR_FRAME}, timeout=120)
            if reply.get("frame") != ANCHOR_FRAME:
                raise CheckError(f"{tag}: /readback 回包 frame={reply.get('frame')!r} ≠ "
                                 f"锚点 {ANCHOR_FRAME}")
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
            "state_frame": reply.get("frame", -1), "velocity": velocity}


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
    return {"loss": loss[0], "sumSq": loss[1], "normalizer": loss[2],
            "dparams": dp, "velocity_grad": dp[0],
            "non_velocity_knobs": dp[1:5],
            "rcas_tail_zero": dp[6:9],
            "rcas_cfg0_grad": dp[5],
            "out": decode_f16_rgba(out_payload),
            "sha": run["shas"]}


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    dataset = OUT / "dataset"
    write_dataset(dataset, WIDTH, HEIGHT)
    specs = [
        ("v0", BASE_VELOCITY - 2.0 * STENCIL_H),
        ("v1", BASE_VELOCITY - STENCIL_H),
        ("base", BASE_VELOCITY),
        ("v3", BASE_VELOCITY + STENCIL_H),
        ("v4", BASE_VELOCITY + 2.0 * STENCIL_H),
        ("base2", BASE_VELOCITY),
    ]
    results = {}
    for tag, velocity in specs:
        port = smoke.pick_rpc_port()
        stage_training_configs(dataset, port, velocity)
        log_path = OUT / f"engine_{tag}.log"
        run = run_once(tag, dataset, port, log_path, OUT / tag, velocity)
        errors = verify_state_passes(run["passes"]) + verify_state_attachments(
            run["attachments"])
        if errors:
            raise CheckError(f"{tag}: " + "；".join(errors))
        reading = read_reading(run)
        results[tag] = {"run": run, "reading": reading, "velocity": velocity}
        print(f"[training_accum_grad_check] {tag}: velocity={velocity:.4g} "
              f"loss={reading['loss']:.9g} dV={reading['velocity_grad']:.9g} "
              f"rcasCfg0Grad={reading['rcas_cfg0_grad']:.9g} frame={run['state_frame']}")
    base = results["base"]["reading"]
    # 结构性零字段（3B-2b-2c 已接入 pass5 adjoint）：reactivenessScale（默认 0 反应性遮罩）
    # 与 accumulationAddedPerFrame（K=1 下当帧 mask.a 不含 +added）必须精确 0；
    # shadingChangeScale / minDisocclusionAccumulation 允许非零但必须有限（不设脆弱零假设）。
    for tag, item in results.items():
        reading = item["reading"]
        dp = reading["dparams"]
        if dp[1] != 0.0:
            raise CheckError(f"{tag}: reactivenessScale 梯度={dp[1]} 非 0（默认遮罩 0）")
        if dp[3] != 0.0:
            raise CheckError(f"{tag}: accumulationAddedPerFrame 梯度={dp[3]} 非 0（K=1 仅下帧）")
        for idx in (2, 4):
            if not math.isfinite(dp[idx]):
                raise CheckError(f"{tag}: 旋钮梯度[{idx}]={dp[idx]} 非有限")
        for idx, val in enumerate(reading["rcas_tail_zero"]):
            if val != 0.0:
                raise CheckError(f"{tag}: rcasConfigGrad[{idx + 1}]={val} 非 0")
    # 反锚/自检：base 的 rcas 梯度仍应非零（reduce 扩面没把 rcas 字段弄丢）。
    if not (math.isfinite(base["rcas_cfg0_grad"]) and base["rcas_cfg0_grad"] != 0.0):
        raise CheckError(f"base rcasConfigGrad[0]={base['rcas_cfg0_grad']!r} 非有限/恒 0"
                         "（reduce 扩展把 rcas 字段弄丢或钳坏）")
    # 主判据：raw GPU forward loss 4 阶中心差分（5 点，h=0.1）vs GPU 解析梯度。
    l0 = results["v0"]["reading"]["loss"]
    l1 = results["v1"]["reading"]["loss"]
    l3 = results["v3"]["reading"]["loss"]
    l4 = results["v4"]["reading"]["loss"]
    fd5 = (-l4 + 8.0 * l3 - 8.0 * l1 + l0) / (12.0 * STENCIL_H)
    errors, summary = compare_fd(base["velocity_grad"], fd5)
    summary["stencil"] = {"order": 4, "h": STENCIL_H,
                          "points": [BASE_VELOCITY - 2 * STENCIL_H,
                                     BASE_VELOCITY - STENCIL_H, BASE_VELOCITY,
                                     BASE_VELOCITY + STENCIL_H,
                                     BASE_VELOCITY + 2 * STENCIL_H]}
    s_base = results["base"]["run"]["shas"]
    s_base2 = results["base2"]["run"]["shas"]
    det = all(s_base[k] == s_base2[k] for k in READBACK_ATTACHMENTS)
    readings = {
        "width": WIDTH, "height": HEIGHT,
        "baseVelocityFactor": BASE_VELOCITY,
        "runs": {tag: {"frame": r["run"]["state_frame"], "velocity": r["velocity"],
                        "loss": r["reading"]["loss"],
                        "velocityFactorGrad": r["reading"]["velocity_grad"],
                        "rcasConfigGrad0": r["reading"]["rcas_cfg0_grad"],
                        "shas": r["run"]["shas"], "log": r["run"]["log"]}
                 for tag, r in results.items()},
        "gradientRawFD": summary,
        "rawFDCheck": {"pass": not errors, "errors": errors},
        "determinism": {"bitwise_sha_equal": det},
    }
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")
    print(f"[training_accum_grad_check] 解析={summary['gpu_dL_dvelocityFactor']:.9g} "
          f"rawFD5pt={summary['fd_dL_dvelocityFactor']:.9g} diff={summary['abs_diff']:.3g} "
          f"rel={summary['rel_diff']:.3g} (limit={summary['limit']:.3g})")
    print(f"[training_accum_grad_check] 确定性: bitwise={det}")
    if errors:
        raise CheckError("；".join(errors))
    if not det:
        raise CheckError("base / base2 两跑附件 SHA256 非逐位一致")
    print(f"[training_accum_grad_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


def selftest() -> int:
    # 阳性：合成一个自洽模型（已知解析梯度与 fd 一致）。
    true_grad = 0.0123
    errs, _ = compare_fd(true_grad, true_grad)
    if errs:
        raise CheckError(f"selftest 阳性输入被判红: {errs}")
    # 反锚 1：dL 符号翻转 → 必须红。
    errs, _ = compare_fd(-true_grad, true_grad)
    if not errs:
        raise CheckError("selftest 反锚失败：dL 符号翻转没被判红")
    # 反锚 2：零梯度 → 必须红。
    errs, _ = compare_fd(0.0, true_grad)
    if not errs:
        raise CheckError("selftest 反锚失败：零梯度没被判红")
    # 反锚 3：状态里删掉 training_accum_adjoint → 必须红。
    if not verify_state_passes([p for p in EXPECTED_TRAINING_PASSES
                                if p != "training_accum_adjoint"]):
        raise CheckError("selftest 反锚失败：删 accum adjoint pass 没被判红")
    # 反锚 3b：状态里漏 training_accum_partial 附件 → 必须红。
    if not verify_state_attachments([a for a in EXPECTED_TRAINING_ATTACHMENTS
                                     if a != "training_accum_partial"]):
        raise CheckError("selftest 反锚失败：漏 training_accum_partial 没被判红")
    # 反锚 3c：状态里删掉 training_accum_lr_adjoint / training_reactivity_adjoint → 必须红。
    for missing in ("training_accum_lr_adjoint", "training_reactivity_adjoint"):
        if not verify_state_passes([p for p in EXPECTED_TRAINING_PASSES if p != missing]):
            raise CheckError(f"selftest 反锚失败：删 {missing} pass 没被判红")
    if verify_state_passes(EXPECTED_TRAINING_PASSES) or verify_state_attachments(
            EXPECTED_TRAINING_ATTACHMENTS):
        raise CheckError("selftest 阳性状态被判红")
    # 反锚 4：固定顺序归约模型 —— 漏一块 accum partial 必须与参考不等。
    rcas_blocks = [0.25, -0.125]
    accum_blocks = [0.5, 0.25, -0.75, 1.0]
    reference = reduce_partials_model(rcas_blocks, accum_blocks)
    missing_one = reduce_partials_model(rcas_blocks, accum_blocks[:-1])
    if not check_reduced_value(missing_one, reference, "漏一块 partial"):
        raise CheckError("selftest 反锚失败：漏一块 accum partial 没被判不等")
    # 反锚 5：归约顺序错（accum 块内逆序，f32 非结合）必须与参考不等。
    order_blocks = [16777216.0, 1.0, 1.0, 1.0, 1.0]
    ref_order = reduce_partials_model([0.0], order_blocks, "rcas_then_accum")
    # 模拟归约把 accum 块逆序累加（等价于 accum 块列表反向）：
    wrong_order = reduce_partials_model([0.0], list(reversed(order_blocks)),
                                        "rcas_then_accum")
    if not check_reduced_value(wrong_order, ref_order, "归约顺序错"):
        raise CheckError("selftest 反锚失败：归约顺序错没被判不等")
    print("[training_accum_grad_check] selftest PASS（阳性 1 + 反锚 6）")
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
        print(f"[training_accum_grad_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
