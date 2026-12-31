#!/usr/bin/env python3
"""training_loss_check —— 阶段 3B-2a dev-only 训练 loss 段的真 GPU 夹具（stdlib-only）。

只做编排与对拍；判据本体在引擎图内：
  1. 合成一个 `gt-dynamic-seq-v1` 数据集（输出分辨率 320x180、`rgba32_sfloat` KDXRAW01 GT）；
  2. staging 配置（`configs/` 基准 + `aa=fsr` + `subsystems.lua` 声明 `training` +
     `training.lua enabled=true`），起 headless 引擎；
  3. `POST /readback` 取同帧 `upscale_out` / `training_gt` / `training_dloss` /
     `training_loss_readout` 四枚附件（另加固定三项），`GET /state` 确认图里有
     9 条训练 pass 与 17 枚训练附件（删掉 loss 节点 = 这里点名失败）；
  4. CPU 参考算占位线性 HDR RGB L2 与 dL/dout（`L = Σ(out-gt)²/(3WH)`、
     `dL/dout = 2·(out-gt)/(3WH)`），与 GPU 读回逐项对拍（相对/绝对容差）；
  5. 同配置独立进程再跑一遍，核对 loss/dL 两次一致（确定性）；读数与日志落盘到
     `build/training_fixture/`。

`--selftest`：纯 CPU 反锚自检（错 GT / dL 符号翻 / 状态缺 loss pass 必须判红；
阳性输入必须判绿），不需要 GPU，毫秒级。

退出码：0 = 全部通过；1 = 前置/采集/数值/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import array
import hashlib
import json
import math
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD_KDX = ROOT / "build" / "kdx"
EXE = BUILD_KDX / "kdx"
OUT = ROOT / "build" / "training_fixture"
STAGING = BUILD_KDX / ".training_staging"
WIDTH, HEIGHT = 320, 180
READBACK_ATTACHMENTS = ["upscale_out", "training_gt", "training_dloss",
                        "training_loss_readout"]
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

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402  (stage_configs / engine_env / rpc / quit_and_wait)
import regress  # noqa: E402  (_wait_rpc / _wait_frame)


class CheckError(RuntimeError):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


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


def cpu_reference(gt: list[float], out: list[float], w: int, h: int) -> tuple[float, float, list[float]]:
    """占位线性 HDR RGB L2 与 dL/dout（alpha 忽略）。"""
    n = w * h
    norm = 3.0 * n
    sum_sq = 0.0
    dloss = [0.0] * (n * 4)
    for i in range(n):
        for c in range(3):
            d = out[i * 4 + c] - gt[i * 4 + c]
            sum_sq += d * d
            dloss[i * 4 + c] = 2.0 * d / norm
    return sum_sq / norm, sum_sq, dloss


def compare_reading(gpu_loss: float, gpu_sumsq: float, gpu_norm: float,
                    gpu_dloss: list[float], gt: list[float], out: list[float],
                    w: int, h: int, rel_tol: float = 2e-4,
                    abs_tol: float = 1e-7) -> tuple[list[str], dict]:
    """纯判据（真跑与 selftest 共用）。返回 (错误列表, 读数摘要)。"""
    errors: list[str] = []
    exp_loss, exp_sumsq, exp_dloss = cpu_reference(gt, out, w, h)
    if not (math.isfinite(gpu_loss) and math.isfinite(gpu_sumsq) and math.isfinite(gpu_norm)):
        errors.append(f"GPU loss 读回非有限: loss={gpu_loss} sumSq={gpu_sumsq} norm={gpu_norm}")
    if abs(gpu_norm - 3.0 * w * h) > 1e-6:
        errors.append(f"normalizer {gpu_norm} ≠ 3*W*H ({3.0 * w * h})")
    loss_diff = abs(gpu_loss - exp_loss)
    if loss_diff > abs_tol + rel_tol * abs(exp_loss):
        errors.append(f"loss 不符: gpu={gpu_loss!r} cpu={exp_loss!r} diff={loss_diff!r}")
    sumsq_diff = abs(gpu_sumsq - exp_sumsq)
    if sumsq_diff > abs_tol + rel_tol * abs(exp_sumsq):
        errors.append(f"sumSq 不符: gpu={gpu_sumsq!r} cpu={exp_sumsq!r} diff={sumsq_diff!r}")
    max_abs = 0.0
    bad_pixels = 0
    for i in range(w * h):
        for c in range(3):
            got = gpu_dloss[i * 4 + c]
            exp = exp_dloss[i * 4 + c]
            d = abs(got - exp)
            max_abs = max(max_abs, d)
            if d > abs_tol + rel_tol * abs(exp):
                bad_pixels += 1
        if abs(gpu_dloss[i * 4 + 3]) > abs_tol:
            bad_pixels += 1
    if bad_pixels:
        errors.append(f"dL/dout 有 {bad_pixels} 个分量超出容差（max_abs={max_abs!r}）")
    return errors, {"cpu_loss": exp_loss, "gpu_loss": gpu_loss, "loss_abs_diff": loss_diff,
                    "cpu_sumSq": exp_sumsq, "gpu_sumSq": gpu_sumsq,
                    "sumSq_abs_diff": sumsq_diff, "dloss_max_abs_diff": max_abs,
                    "dloss_bad_components": bad_pixels}


def verify_state_passes(pass_names: list[str]) -> list[str]:
    errors = []
    for want in EXPECTED_TRAINING_PASSES:
        if want not in pass_names:
            errors.append(f"/state 图里缺训练 pass '{want}'（删 loss 节点 = 这里红）")
    return errors


def stage_training_configs(dataset: Path, port: int) -> None:
    # 复用 smoke 的 staging（配置基准 + headless/尺寸/aa/fsr temporal=false + RPC 端口）。
    smoke.STAGING = STAGING
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=None, aa="fsr",
                        fsr_temporal=False, fsr_jitter=False, rpc_port=port)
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


def run_once(tag: str, dataset: Path, port: int, log_path: Path, out_dir: Path) -> dict:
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
            regress._wait_frame(port, 6, proc, int(max(1, deadline - time.monotonic())),
                                poll=0.01, tolerant=True)
            reply = smoke.rpc(port, "/readback",
                              {"dir": str(out_dir), "prefix": "tr_",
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
    files = reply.get("files") or []
    # 按 manifest 的 attachments 名找对应 .bin（响应同时给绝对路径 files 与 manifest）。
    manifest_path = Path(reply["manifest"])
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    by_name = {a["name"]: out_dir / a["file"] for a in manifest["attachments"]}
    for want in READBACK_ATTACHMENTS:
        if want not in by_name:
            raise CheckError(f"{tag}: /readback 缺附件 {want}（manifest={manifest_path}）")
    caps = state.get("capabilities", {})
    pass_names = [p.get("name") for p in caps.get("passes", []) if isinstance(p, dict)]
    att_names = [a.get("name") for a in caps.get("attachments", []) if isinstance(a, dict)]
    for want in EXPECTED_TRAINING_ATTACHMENTS:
        if want not in att_names:
            raise CheckError(f"{tag}: /state 能力段缺训练附件 {want}")
    return {"tag": tag, "log": str(log_path), "manifest": str(manifest_path),
            "files": [str(by_name[n]) for n in READBACK_ATTACHMENTS],
            "file_sha256": {n: sha256_bytes(by_name[n].read_bytes()) for n in READBACK_ATTACHMENTS},
            "passes": pass_names, "attachments": att_names, "state_frame": state.get("frame",
                                                                                   -1),
            "by_name": by_name}


def read_reading(run: dict) -> dict:
    gt_meta, gt_payload = parse_raw(run["by_name"]["training_gt"])
    out_meta, out_payload = parse_raw(run["by_name"]["upscale_out"])
    dloss_meta, dloss_payload = parse_raw(run["by_name"]["training_dloss"])
    readout_meta, readout_payload = parse_raw(run["by_name"]["training_loss_readout"])
    if (gt_meta["width"], gt_meta["height"]) != (WIDTH, HEIGHT):
        raise CheckError(f"training_gt 尺寸 {gt_meta['width']}x{gt_meta['height']} 不符")
    if (out_meta["width"], out_meta["height"]) != (WIDTH, HEIGHT):
        raise CheckError(f"upscale_out 尺寸 {out_meta['width']}x{out_meta['height']} 不符")
    if (dloss_meta["width"], dloss_meta["height"]) != (WIDTH, HEIGHT):
        raise CheckError(f"training_dloss 尺寸 {dloss_meta['width']}x{dloss_meta['height']} 不符")
    if (readout_meta["width"], readout_meta["height"]) != (1, 1):
        raise CheckError(f"training_loss_readout 尺寸 {readout_meta['width']}x{readout_meta['height']} ≠ 1x1")
    readout = decode_f32_rgba(readout_payload)
    if len(readout) != 4:
        raise CheckError("training_loss_readout payload 不是 1 个 float4")
    return {"gt": decode_f32_rgba(gt_payload), "out": decode_f16_rgba(out_payload),
            "dloss": decode_f32_rgba(dloss_payload),
            "loss": readout[0], "sumSq": readout[1], "normalizer": readout[2],
            "sha": run["file_sha256"]}


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    dataset = OUT / "dataset"
    gt_expected = write_dataset(dataset, WIDTH, HEIGHT)
    runs = []
    for i, tag in enumerate(("run1", "run2"), 1):
        port = smoke.pick_rpc_port()
        stage_training_configs(dataset, port)
        log_path = OUT / f"engine_{tag}.log"
        run = run_once(tag, dataset, port, log_path, OUT / tag)
        errors = verify_state_passes(run["passes"])
        if errors:
            raise CheckError(f"{tag}: " + "；".join(errors))
        reading = read_reading(run)
        # GPU GT 上传必须与数据集逐位一致。
        if len(reading["gt"]) != len(gt_expected):
            raise CheckError(f"{tag}: training_gt 元素数不符")
        gt_max = max(abs(a - b) for a, b in zip(reading["gt"], gt_expected))
        if gt_max > 1e-6:
            raise CheckError(f"{tag}: training_gt 与数据集 GT 不一致（max={gt_max}）")
        errors, summary = compare_reading(reading["loss"], reading["sumSq"],
                                          reading["normalizer"], reading["dloss"],
                                          reading["gt"], reading["out"], WIDTH, HEIGHT)
        if errors:
            raise CheckError(f"{tag}: " + "；".join(errors))
        runs.append({"run": tag, "frame": run["state_frame"], "summary": summary,
                     "sha": reading["sha"], "log": run["log"],
                     "manifest": run["manifest"]})
        print(f"[training_loss_check] {tag}: loss={summary['gpu_loss']:.9g} "
              f"cpu={summary['cpu_loss']:.9g} diff={summary['loss_abs_diff']:.3g} "
              f"dL_max_diff={summary['dloss_max_abs_diff']:.3g} frame={run['state_frame']}")
    # 两跑确定性：loss readout 与 dLoss 逐字节一致（同帧静态场景 + 固定归约顺序）；
    # 若硬件浮点差异导致不一致则用容差复核，并在读数里记实际 max diff。
    sha1, sha2 = runs[0]["sha"], runs[1]["sha"]
    deterministic = all(sha1[k] == sha2[k] for k in ("training_loss_readout",
                                                     "training_dloss", "training_gt"))
    # 即使字节不同，也要求数值差在极紧容差内（并记录）。直接重读两个 run 的 dLoss。
    def load_dloss(tag: str) -> list[float]:
        man = json.loads((OUT / tag / "manifest.json").read_text(encoding="utf-8"))
        ent = next(a for a in man["attachments"] if a["name"] == "training_dloss")
        _, payload = parse_raw(OUT / tag / ent["file"])
        return decode_f32_rgba(payload)
    d1, d2 = load_dloss("run1"), load_dloss("run2")
    max_det = max((abs(a - b) for a, b in zip(d1, d2)), default=0.0)
    if not deterministic and max_det > 1e-5:
        raise CheckError(f"两跑非确定：dLoss max diff={max_det}（sha/数值都超出容差）")
    readings = {"width": WIDTH, "height": HEIGHT, "dataset_gt_sha256": None,
                "runs": runs, "determinism": {"bitwise_sha_equal": deterministic,
                                               "dloss_max_abs_diff": max_det}}
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")
    print(f"[training_loss_check] 确定性: bitwise={deterministic} dLoss_max_diff={max_det:.3g}")
    print(f"[training_loss_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


def selftest() -> int:
    w, h = 4, 3
    gt = make_gt_pixels(w, h)
    out = [v + 0.05 * ((i % 5) - 2) for i, v in enumerate(gt)]
    loss, sumsq, dloss = cpu_reference(gt, out, w, h)
    norm = 3.0 * w * h
    # 阳性锚点
    errs, _ = compare_reading(loss, sumsq, norm, dloss, gt, out, w, h)
    if errs:
        raise CheckError(f"selftest 阳性输入被判红: {errs}")
    # 反锚 1：错 GT（GT 改 1 个像素）→ loss/dL 对拍必须红。
    bad_gt = list(gt)
    bad_gt[0] += 1.0
    errs, _ = compare_reading(loss, sumsq, norm, dloss, bad_gt, out, w, h)
    if not errs:
        raise CheckError("selftest 反锚失败：错 GT 没被判红")
    # 反锚 2：dL/dout 符号翻转 → 必须红。
    flip = list(dloss)
    for i in range(w * h):
        for c in range(3):
            flip[i * 4 + c] = -flip[i * 4 + c]
    errs, _ = compare_reading(loss, sumsq, norm, flip, gt, out, w, h)
    if not errs:
        raise CheckError("selftest 反锚失败：dL 符号翻转没被判红")
    # 反锚 3：状态删掉 loss 节点（pass 名单缺 training_loss）→ 必须红。
    if not verify_state_passes(["training_gt_upload", "training_loss_reduce",
                                "training_rcas_adjoint", "training_accum_adjoint",
                                "training_accum_lr_adjoint", "training_reactivity_adjoint",
                                "training_dparams_reduce"]):
        raise CheckError("selftest 反锚失败：删 loss 节点没被判红")
    if verify_state_passes(EXPECTED_TRAINING_PASSES):
        raise CheckError("selftest 阳性状态被判红")
    print("[training_loss_check] selftest PASS（阳性 2 + 反锚 3）")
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
        print(f"[training_loss_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
