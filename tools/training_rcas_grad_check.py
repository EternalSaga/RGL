#!/usr/bin/env python3
"""training_rcas_grad_check —— 阶段 3B-2b-1 dev-only rcas adjoint 真 GPU 夹具（stdlib-only）。

只做编排与对拍；判据本体在引擎图内：
  1. 合成一个 `gt-dynamic-seq-v1` 数据集（输出分辨率 320x180、`rgba32_sfloat` KDXRAW01 GT）；
  2. staging 配置（`configs/` 基准 + `aa=fsr` + `subsystems.lua` 声明 `training` +
     `training.lua enabled=true`），并在 staging `runtime.lua` 的 `fsr.tunables` 表里
     **直写** `sharpness`（默认 / +ε / −ε 三档；不使用不支持的嵌套 `--set`）；
  3. `/readback` 取同帧 `upscale_out` / `training_gt` / `training_dloss` /
     `training_loss_readout` / `training_dparams_readout`，`/state` 确认图里有 9 条训练
     pass 与 17 枚训练附件（删掉 adjoint / 归约 = 这里点名失败）；
  4. GPU 解析梯度 = `training_dparams_readout` 的 `rcasConfigGrad[0]`（`dL/d(asfloat(rcasConfig[0]))`）；
     主机链式法则 `dL/dsharpness = dL/drcasConfig[0] * (2*ln2*s)`（`s = exp2(2*sharpness-2)`，
     与主机 `upscaleRcasConfig` 同式）；
  5. **主判据 = raw GPU forward loss 中心差分**：`dL/dsharpness`（解析）vs 4 阶中心差分
     `(-L(0.4)+8L(0.3)-8L(0.1)+L(0.0))/(12*0.1)`（默认 sharpness=0.2，h=0.1；5 点各一次真跑）。
     选 5 点/大 h 的原因（实测量化排查）：3 点 ±0.05 受 rgba16 输出量化 + 曲率影响残差
     ~2.5e-5（rel ~19%）；5 点 4 阶消曲率并用更大 h 压低量化噪声，残差 ~1e-6（rel ~1%）。
     记录 abs/rel diff；阈值按实测定；
  6. 默认档独立进程再跑一遍，核对全部附件逐位一致：读数与日志落盘
     `build/training_fixture_rcas_grad/`。

`--selftest`：纯 CPU 反锚自检（dL 符号翻 / 零梯度 / 状态缺 adjoint 必判红；阳性判绿），
不需要 GPU，毫秒级。

退出码：0 = 全部通过；1 = 前置/采集/数值/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import json
import math
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD_KDX = ROOT / "build" / "kdx"
EXE = BUILD_KDX / "kdx"
OUT = ROOT / "build" / "training_fixture_rcas_grad"
STAGING = BUILD_KDX / ".training_rcas_grad_staging"
WIDTH, HEIGHT = 320, 180
DEFAULT_SHARPNESS = 0.2
STENCIL_H = 0.1
DIAG_EPS = 0.05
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
TWO_LN2 = 2.0 * math.log(2.0)

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402


class CheckError(RuntimeError):
    pass


def sha256_bytes(data: bytes) -> str:
    import hashlib
    return hashlib.sha256(data).hexdigest()


def pack_raw(width: int, height: int, format_tag: str, payload: bytes) -> bytes:
    import struct
    tag = format_tag.encode("ascii")
    if len(tag) >= 24:
        raise CheckError(f"format tag too long: {format_tag!r}")
    bpp = {"rgba32_sfloat": 16, "rgba16_sfloat": 8}[format_tag]
    header = struct.pack("<8sIIII24sQQ", b"KDXRAW01", width, height, bpp, len(tag),
                         tag + b"\0" * (24 - len(tag)), len(payload), 0)
    return header + payload


def parse_raw(path: Path) -> tuple[dict, bytes]:
    import struct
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
    import struct
    if len(payload) % 16 != 0:
        raise CheckError("rgba32 payload 不是 16B 对齐")
    return list(struct.unpack(f"<{len(payload) // 4}f", payload))


def decode_f16_rgba(payload: bytes) -> list[float]:
    import struct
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
    import struct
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


def rcas_config_s(sharpness: float) -> float:
    """与主机 `upscaleRcasConfig` 同式：s = exp2(-(-2*sharpness+2))。"""
    return 2.0 ** (2.0 * sharpness - 2.0)


def sharpness_grad_from_gpu(rcas_cfg_grad0: float, sharpness: float) -> float:
    """主机链式法则：dL/dsharpness = dL/d(rcasConfig[0]) * 2*ln2*s。"""
    return rcas_cfg_grad0 * TWO_LN2 * rcas_config_s(sharpness)


def compare_fd(gpu_grad_cfg0: float, sharpness: float, fd: float,
               rel_tol: float = 0.02, abs_tol: float = 1e-7) -> tuple[list[str], dict]:
    """纯判据（真跑与 selftest 共用）：解析链式梯度 vs raw GPU loss 差分值 fd。"""
    errors: list[str] = []
    gpu_dsharp = sharpness_grad_from_gpu(gpu_grad_cfg0, sharpness)
    if not (math.isfinite(gpu_dsharp) and math.isfinite(fd)):
        errors.append(f"梯度非有限: gpu={gpu_dsharp} fd={fd}")
    if gpu_grad_cfg0 == 0.0:
        errors.append("rcasConfigGrad[0] 恒 0（adjoint 未写/参数读错）")
    diff = abs(gpu_dsharp - fd)
    limit = abs_tol + rel_tol * max(abs(fd), abs(gpu_dsharp))
    if diff > limit:
        errors.append(f"dL/dsharpness 不符: gpu={gpu_dsharp!r} fd={fd!r} "
                      f"diff={diff!r} limit={limit!r}")
    return errors, {"gpu_rcasConfigGrad0": gpu_grad_cfg0, "gpu_dL_dsharpness": gpu_dsharp,
                    "fd_dL_dsharpness": fd, "abs_diff": diff, "limit": limit,
                    "rel_diff": diff / max(1e-12, abs(fd)),
                    "sharpness": sharpness,
                    "chain_factor": TWO_LN2 * rcas_config_s(sharpness)}


def verify_state_passes(pass_names: list[str]) -> list[str]:
    errors = []
    for want in EXPECTED_TRAINING_PASSES:
        if want not in pass_names:
            errors.append(f"/state 图里缺训练 pass '{want}'（删 adjoint/归约 = 这里红）")
    return errors


def insert_sharpness_tunable(runtime_path: Path, sharpness: float | None) -> None:
    """在 staging runtime.lua 的 fsr 块里直写 `tunables = { sharpness = ... }`。"""
    if sharpness is None:
        return
    text = runtime_path.read_text(encoding="utf-8")
    if "tunables = {" in text:
        raise CheckError(f"{runtime_path} 已有 tunables 表（staging 不干净）")
    m = re.search(r"^([ \t]*)fsr = \{\s*$", text, re.M)
    if not m:
        raise CheckError(f"{runtime_path} 找不到 fsr = {{ 块（staging 模板变了）")
    indent = m.group(1) + "    "
    insert = f"{indent}tunables = {{ sharpness = {sharpness:.17g} }},\n"
    pos = m.end() + 1
    runtime_path.write_text(text[:pos] + insert + text[pos:], encoding="utf-8")


def stage_training_configs(dataset: Path, port: int, sharpness: float | None) -> None:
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
    insert_sharpness_tunable(STAGING / "runtime.lua", sharpness)


def run_once(tag: str, dataset: Path, port: int, log_path: Path, out_dir: Path,
             sharpness: float | None) -> dict:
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
                              {"dir": str(out_dir), "prefix": "rc_",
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
    for want in EXPECTED_TRAINING_ATTACHMENTS:
        if want not in att_names:
            raise CheckError(f"{tag}: /state 能力段缺训练附件 {want}")
    return {"tag": tag, "log": str(log_path), "manifest": str(manifest_path),
            "shas": {n: sha256_bytes(by_name[n].read_bytes()) for n in READBACK_ATTACHMENTS},
            "by_name": by_name, "passes": pass_names, "attachments": att_names,
            "state_frame": state.get("frame", -1), "sharpness": sharpness}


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
            "dparams": dp, "rcas_gt_zero": dp[6:9],
            "knob_grads": dp[0:5], "out": decode_f16_rgba(out_payload),
            "sha": run["shas"]}


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    dataset = OUT / "dataset"
    write_dataset(dataset, WIDTH, HEIGHT)
    specs = [
        ("base", None, DEFAULT_SHARPNESS),
        ("s0", DEFAULT_SHARPNESS - 2.0 * STENCIL_H, DEFAULT_SHARPNESS - 2.0 * STENCIL_H),
        ("s1", DEFAULT_SHARPNESS - STENCIL_H, DEFAULT_SHARPNESS - STENCIL_H),
        ("s15", DEFAULT_SHARPNESS - DIAG_EPS, DEFAULT_SHARPNESS - DIAG_EPS),
        ("s25", DEFAULT_SHARPNESS + DIAG_EPS, DEFAULT_SHARPNESS + DIAG_EPS),
        ("s3", DEFAULT_SHARPNESS + STENCIL_H, DEFAULT_SHARPNESS + STENCIL_H),
        ("s4", DEFAULT_SHARPNESS + 2.0 * STENCIL_H, DEFAULT_SHARPNESS + 2.0 * STENCIL_H),
        ("base2", None, DEFAULT_SHARPNESS),
    ]
    results = {}
    for tag, sharp_arg, effective in specs:
        port = smoke.pick_rpc_port()
        stage_training_configs(dataset, port, sharp_arg)
        log_path = OUT / f"engine_{tag}.log"
        run = run_once(tag, dataset, port, log_path, OUT / tag, sharp_arg)
        errors = verify_state_passes(run["passes"])
        if errors:
            raise CheckError(f"{tag}: " + "；".join(errors))
        reading = read_reading(run)
        results[tag] = {"run": run, "reading": reading, "effective": effective}
        print(f"[training_rcas_grad_check] {tag}: sharpness={effective:.4g} "
              f"loss={reading['loss']:.9g} rcasCfg0Grad={reading['dparams'][5]:.9g} "
              f"frame={run['state_frame']}")
    base = results["base"]["reading"]
    # 结构性零字段（3B-2b-2c 已接入 pass5 adjoint）：reactivenessScale（默认 0 遮罩）/
    # accumulationAddedPerFrame（K=1 仅下帧 updated.y）必须精确 0；shadingChangeScale /
    # minDisocclusionAccumulation 允许非零但必须有限（不设脆弱零假设）；rcasConfigGrad[1..3]
    # 必须精确 0（本夹具主判据 = rcasConfigGrad[0]）。
    for tag, item in results.items():
        reading = item["reading"]
        knobs = reading["knob_grads"]
        if knobs[1] != 0.0:
            raise CheckError(f"{tag}: reactivenessScale 梯度={knobs[1]} 非 0（默认遮罩 0）")
        if knobs[3] != 0.0:
            raise CheckError(f"{tag}: accumulationAddedPerFrame 梯度={knobs[3]} 非 0（K=1 仅下帧）")
        for idx in (0, 2, 4):
            if not math.isfinite(knobs[idx]):
                raise CheckError(f"{tag}: 旋钮梯度[{idx}]={knobs[idx]} 非有限")
        for idx, val in enumerate(reading["rcas_gt_zero"]):
            if val != 0.0:
                raise CheckError(f"{tag}: rcasConfigGrad[{idx + 1}]={val} 非 0")
    # 主判据：raw GPU forward loss 4 阶中心差分（5 点，h=0.1）vs 主机链式解析梯度。
    l0 = results["s0"]["reading"]["loss"]
    l1 = results["s1"]["reading"]["loss"]
    l3 = results["s3"]["reading"]["loss"]
    l4 = results["s4"]["reading"]["loss"]
    fd5 = (-l4 + 8.0 * l3 - 8.0 * l1 + l0) / (12.0 * STENCIL_H)
    errors, summary = compare_fd(base["dparams"][5], DEFAULT_SHARPNESS, fd5)
    summary["stencil"] = {"order": 4, "h": STENCIL_H,
                          "points": [DEFAULT_SHARPNESS - 2 * STENCIL_H,
                                     DEFAULT_SHARPNESS - STENCIL_H, DEFAULT_SHARPNESS,
                                     DEFAULT_SHARPNESS + STENCIL_H,
                                     DEFAULT_SHARPNESS + 2 * STENCIL_H]}
    # 诊断：3 点 ±0.05 原始中心差分（量化+曲率残差更大，如实记录不参与主判据）
    l15 = results["s15"]["reading"]["loss"]
    l25 = results["s25"]["reading"]["loss"]
    fd3 = (l25 - l15) / (2.0 * DIAG_EPS)
    diag3 = {"eps": DIAG_EPS, "fd_dL_dsharpness": fd3,
             "gpu_dL_dsharpness": summary["gpu_dL_dsharpness"],
             "abs_diff": abs(summary["gpu_dL_dsharpness"] - fd3),
             "rel_diff": abs(summary["gpu_dL_dsharpness"] - fd3) / max(1e-12, abs(fd3))}
    s_base = results["base"]["run"]["shas"]
    s_base2 = results["base2"]["run"]["shas"]
    det = all(s_base[k] == s_base2[k] for k in READBACK_ATTACHMENTS)
    readings = {
        "width": WIDTH, "height": HEIGHT,
        "defaultSharpness": DEFAULT_SHARPNESS,
        "runs": {tag: {"frame": r["run"]["state_frame"], "sharpness": r["effective"],
                        "loss": r["reading"]["loss"],
                        "rcasConfigGrad0": r["reading"]["dparams"][5],
                        "shas": r["run"]["shas"], "log": r["run"]["log"]}
                 for tag, r in results.items()},
        "gradientRawFD": summary,
        "diagnostic3pt": diag3,
        "rawFDCheck": {"pass": not errors, "errors": errors},
        "determinism": {"bitwise_sha_equal": det},
    }
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")
    print(f"[training_rcas_grad_check] 解析={summary['gpu_dL_dsharpness']:.9g} "
          f"rawFD5pt={summary['fd_dL_dsharpness']:.9g} diff={summary['abs_diff']:.3g} "
          f"rel={summary['rel_diff']:.3g} (limit={summary['limit']:.3g})")
    print(f"[training_rcas_grad_check] 诊断3pt±{DIAG_EPS}: fd={diag3['fd_dL_dsharpness']:.9g} "
          f"diff={diag3['abs_diff']:.3g} rel={diag3['rel_diff']:.3g}")
    print(f"[training_rcas_grad_check] 确定性: bitwise={det}")
    if errors:
        raise CheckError("；".join(errors))
    if not det:
        raise CheckError("base / base2 两跑附件 SHA256 非逐位一致")
    print(f"[training_rcas_grad_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


def selftest() -> int:
    # 阳性：合成一个自洽模型（已知 dL/dsharp 与 L± 一致）。
    sharp = DEFAULT_SHARPNESS
    s = rcas_config_s(sharp)
    true_dsharp = -0.0123
    cfg0_grad = true_dsharp / (TWO_LN2 * s)
    errs, _ = compare_fd(cfg0_grad, sharp, true_dsharp)
    if errs:
        raise CheckError(f"selftest 阳性输入被判红: {errs}")
    # 反锚 1：dL 符号翻转 → 必须红。
    errs, _ = compare_fd(-cfg0_grad, sharp, true_dsharp)
    if not errs:
        raise CheckError("selftest 反锚失败：dL 符号翻转没被判红")
    # 反锚 2：零梯度 → 必须红。
    errs, _ = compare_fd(0.0, sharp, true_dsharp)
    if not errs:
        raise CheckError("selftest 反锚失败：零梯度没被判红")
    # 反锚 3：状态里删掉 rcas adjoint → 必须红。
    if not verify_state_passes(["training_gt_upload", "training_loss",
                                "training_loss_reduce", "training_dparams_reduce"]):
        raise CheckError("selftest 反锚失败：删 adjoint pass 没被判红")
    if verify_state_passes(EXPECTED_TRAINING_PASSES):
        raise CheckError("selftest 阳性状态被判红")
    # 反锚 4：链式因子错（漏 2*ln2*s）→ 必须红。
    errs, _ = compare_fd(cfg0_grad / (TWO_LN2 * s), sharp, true_dsharp)
    if not errs:
        raise CheckError("selftest 反锚失败：链式因子错没被判红")
    print("[training_rcas_grad_check] selftest PASS（阳性 1 + 反锚 4）")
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
        print(f"[training_rcas_grad_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
