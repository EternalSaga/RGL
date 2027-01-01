#!/usr/bin/env python3
"""training_sensitivity_check —— 数学视图阶段 2 第 2 步 dev-only 敏感度/归因报告真 GPU 夹具
（stdlib-only，不进 gates）。

只做编排与验收；判据本体在 `kdxbase`（`sensitivity_report` 纯值分类）+ `imgqa
sensitivity-report`（仪器层）：
  1. 合成 `gt-dynamic-seq-v1` 数据集（输出分辨率 320x180，`rgba32_sfloat` KDXRAW01 GT）；
  2. staging 配置照 `training_lowres_grad_check.py` 的形态（`aa=fsr` +
     `render_scale=0.5`（render 160x90 / 输出 320x180）+ `fsr.temporal=true` +
     `fsr.jitter=true` + `subsystems.lua` 声明 `training` + `training.lua enabled=true` +
     `camera.lua frame_yaw` 帧驱动运动 + `runtime.lua fixed_frame_time_ms` 去墙钟）并在
     staging `runtime.lua` 的 `fsr.tunables` 表里直写 6 旋钮（velocity_factor 落在
     velocityFactor 梯度非饱和区；shading/minDis 保持非零激励）；
  3. headless 起引擎，`/readback` 锚定绝对帧 2，点名全部浮点梯度附件（含 5 枚新增：
     `training_rcas_dinput` / `training_accum_dmask_local` / `training_accum_dluma_local`
     （r32_sfloat）/ `training_accum_dmask` / `training_accum_dluma`（r32_sfloat）+
     `training_instability_dmask`），同时取 `/state` 存 `state.json`（报告要用同一配置的
     state；断言 `fsr.tunables` 活值 == staging 写入值）；检查 `/state.capabilities.passes`
     含 9 条训练 pass、`/readback` manifest 含全部请求附件、日志无 `[error]`；
  4. 调 `build/tools/imgqa/imgqa sensitivity-report --readback ... --state ... --json ...`
     生成 `build/training_fixture_sensitivity/report.json`；解析并断言：
       · `summary.ok==true`、`active==4`、`structuralZero==2`、其余计数 0、
         `readoutTailZero==true`；
       · 结构性零清单精确 = `reactiveness_scale(defaultZeroInput)` +
         `accumulation_added_per_frame(k1NextFrameOnly)`，两者 `semanticGradient==0.0`；
         「结构零」是**语义声明**（常量零输入 / next-frame-only），不是"恰好量到 0"；
       · 4 个 active = `velocity_factor` / `shading_change_scale` /
         `min_disocclusion_accumulation` / `sharpness`，语义梯度有限且 != 0；
       · `sharpness` 语义梯度 == raw * 2*ln2*exp2(2*sharpness-2)（相对误差 1e-6）；
       · attachments 含全部请求浮点附件（至少 `training_dloss` / `training_rcas_dinput` /
         `training_accum_dmask_local` / `training_accum_dluma_local` /
         `training_accum_dmask` / `training_accum_dluma` / `training_instability_dmask` /
         `training_dparams_readout`），`nonFinitePixels==0`、`pixels>0`；逐 pass 范数里
         至少 `training_dloss` / `training_rcas_dinput` / `training_accum_dmask_local` /
         `training_accum_dmask` 的 `l2Norm > 0`（其余允许因 anchor frame 2 的 pass6
         gate/条件而 0，如实记录，不断言脆弱全非零）；
       · 与既有夹具 `build/training_fixture_lowres_grad/readings.json` 的相同结构性零口径
         交叉（旧产物不存在则跳过并记录，不依赖它通过）。
  5. 确定性：同 staging 配置独立进程再跑一遍（换 port，`run_base` / `run_dup` 分别落盘），
     请求回读附件 SHA256 逐位相同，且两次 `report.json` 字节完全相同（`frame` 取
     manifest.frame=2，不随 `/state` 多跑帧漂）；
  6. 反锚（实跑，不放宽）：
       · **坏 adjoint（报告抓到）**：复制 `run_base` 回读目录，用 struct 直接改副本
         `training_dparams_readout` payload 的 12 float：① readout[2]（shading_change_scale）
         置 0.0 → imgqa rc=1、`summary.ok=false`、`status=="undeclaredZero"`、stdout 打
         `VIOLATION shading_change_scale`；② readout[1]（reactiveness_scale，结构零）置
         0.25 → imgqa rc=1、`status=="declaredZeroButNonzero"`、
         `summary.declaredZeroButNonzero==1`；
       · **错结构零声明（检查抓到）**：`--selftest` 里纯 CPU 断言 `validate_report` 拒绝
         「把 `reactiveness_scale` 声明改错」的报告（status 改 active / 结构零口径改
         `none` / 手写 expected zeros 改错 / 梯度非 0 等）；C++ 单测
         `tests/test_sensitivity_report.cppm` 的用例
         `sensitivity_report: 反锚 1（错结构零声明 → undeclaredZero / declaredZeroButNonzero）`
         已对真 `upscaleBackwardCompletenessSpecs()` 拷贝做 structuralZero
         `none↔defaultZeroInput` 变异并断言 `undeclaredZero`/`declaredZeroButNonzero`
         （本脚本不重复编译/改 C++ 源码来注入）。
  7. 读数落盘 `build/training_fixture_sensitivity/readings.json`（不入 git；含 tunables /
     frameYaw / 6 参数 raw+semantic / structuralZeros / 附件摘要 / 确定性与反锚结果 / 日志
     路径）。

`--selftest`：纯 CPU（不启引擎），KDXRAW01 读写 + float32/payload 变异 + `validate_report`
阳性 1 + 反锚（错结构零口径 / 声明与量值矛盾 / 结构零清单缺项 / active 数不对 / sharpness
语义不符 / attachment 缺项 / nonFinite 非 0 / 要求非零附件却 0 / 确定性布尔 false / 手写
expected zeros 改错）。输出 `selftest PASS（阳性 N + 反锚 M）`。

退出码：0 = 全部通过；1 = 前置/采集/断言/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import hashlib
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
IMGQA = ROOT / "build" / "tools" / "imgqa" / "imgqa"
OUT = ROOT / "build" / "training_fixture_sensitivity"
STAGING = BUILD_KDX / ".training_sensitivity_staging"
WIDTH, HEIGHT = 320, 180
RENDER_SCALE = 0.5
ANCHOR_FRAME = 2
FRAME_YAW = 0.005

# 6 旋钮（staging 直写进 `runtime.lua` 的 `fsr.tunables`；如实记入 readings）。
# 调参目标：anchor frame 2 的单帧报告 4 个非结构零参数全 active（语义梯度有限且 != 0），
# 2 个结构零参数恰 0。velocity_factor 取非饱和区（默认 1.0 在 yaw 0.005 下饱和 ⟹
# velocityFactor 梯度 0）；shading_change_scale=1.0 / sharpness=0.2（AMD 样例）/
# min_disocclusion_accumulation=-1/3（vendor 默认）保持激励；reactiveness_scale 与
# accumulation_added_per_frame 保持默认（结构性零由声明表给出，不靠调值凑）。
TUNABLES = {
    "velocity_factor": 0.05,
    "reactiveness_scale": 1.0,
    "shading_change_scale": 1.0,
    "accumulation_added_per_frame": 1.0 / 3.0,
    "min_disocclusion_accumulation": -1.0 / 3.0,
    "sharpness": 0.2,
}
STATE_TUNABLE_KEYS = {
    "velocity_factor": "velocityFactor",
    "reactiveness_scale": "reactivenessScale",
    "shading_change_scale": "shadingChangeScale",
    "accumulation_added_per_frame": "accumulationAddedPerFrame",
    "min_disocclusion_accumulation": "minDisocclusionAccumulation",
    "sharpness": "sharpness",
}
READBACK_ATTACHMENTS = [
    "upscale_out", "training_gt", "training_dloss", "training_loss_readout",
    "training_dparams_readout", "training_rcas_dinput", "training_accum_dmask_local",
    "training_accum_dluma_local", "training_accum_dmask", "training_accum_dluma",
    "training_instability_dmask",
]
EXPECTED_TRAINING_PASSES = [
    "training_gt_upload", "training_loss", "training_loss_reduce", "training_rcas_adjoint",
    "training_accum_adjoint", "training_accum_lr_adjoint", "training_instability_adjoint",
    "training_reactivity_adjoint", "training_dparams_reduce",
]
PARAM_EXPECT = {
    "velocity_factor": 0,
    "reactiveness_scale": 1,
    "shading_change_scale": 2,
    "accumulation_added_per_frame": 3,
    "min_disocclusion_accumulation": 4,
    "sharpness": 5,
}
ACTIVE_EXPECT = ["velocity_factor", "shading_change_scale",
                 "min_disocclusion_accumulation", "sharpness"]
STRUCTURAL_ZERO_EXPECT = {
    "reactiveness_scale": "defaultZeroInput",
    "accumulation_added_per_frame": "k1NextFrameOnly",
}
REQUIRED_REPORT_ATTACHMENTS = [
    "training_dloss", "training_rcas_dinput", "training_accum_dmask_local",
    "training_accum_dluma_local", "training_accum_dmask", "training_accum_dluma",
    "training_instability_dmask", "training_dparams_readout",
]
REQUIRED_NONZERO_ATTACHMENTS = [
    "training_dloss", "training_rcas_dinput", "training_accum_dmask_local",
    "training_accum_dmask",
]
OLD_LOWRES_READINGS = ROOT / "build" / "training_fixture_lowres_grad" / "readings.json"
SHARPNESS_REL_TOL = 1e-6

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402


class CheckError(RuntimeError):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def f32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


# ── KDXRAW01 容器读写（脚本自持，不赖 imgqa；selftest 覆盖）────────────────────────────
RAW_BPP = {"rgba32_sfloat": 16, "rgba16_sfloat": 8, "r32_sfloat": 4, "r16_sfloat": 2}
RAW_HEADER_BYTES = 64


def pack_raw(width: int, height: int, format_tag: str, payload: bytes) -> bytes:
    tag = format_tag.encode("ascii")
    if len(tag) >= 24:
        raise CheckError(f"format tag too long: {format_tag!r}")
    if format_tag not in RAW_BPP:
        raise CheckError(f"未知 format tag: {format_tag!r}")
    bpp = RAW_BPP[format_tag]
    if len(payload) != width * height * bpp:
        raise CheckError(f"payload 长度 {len(payload)} != {width}x{height}x{bpp}")
    header = struct.pack("<8sIIII24sQQ", b"KDXRAW01", width, height, bpp, len(tag),
                         tag + b"\0" * (24 - len(tag)), len(payload), 0)
    return header + payload


def parse_raw_bytes(data: bytes, what: str = "raw") -> tuple[dict, bytes]:
    if len(data) < RAW_HEADER_BYTES:
        raise CheckError(f"{what}: 小于 64B 容器头")
    magic, w, h, bpp, tag_len, tag_raw, payload_bytes, reserved = struct.unpack_from(
        "<8sIIII24sQQ", data, 0)
    if magic != b"KDXRAW01":
        raise CheckError(f"{what}: magic 非法")
    tag = tag_raw[:tag_len].decode("ascii", "replace")
    if reserved != 0 or payload_bytes != w * h * bpp or len(data) - RAW_HEADER_BYTES != payload_bytes:
        raise CheckError(f"{what}: 头字段不自洽")
    return ({"width": w, "height": h, "bytesPerPixel": bpp, "format": tag,
             "payloadBytes": payload_bytes}, data[RAW_HEADER_BYTES:])


def parse_raw(path: Path) -> tuple[dict, bytes]:
    return parse_raw_bytes(path.read_bytes(), str(path))


def read_dparams_readout_f32(path: Path) -> tuple[dict, list[float]]:
    meta, payload = parse_raw(path)
    if meta["format"] != "rgba32_sfloat" or (meta["width"], meta["height"]) != (3, 1) \
            or meta["payloadBytes"] != 48:
        raise CheckError(f"{path}: training_dparams_readout 不是 rgba32_sfloat 3x1/48B")
    return meta, list(struct.unpack("<12f", payload))


def mutate_readout_float(raw_bytes: bytes, index: int, value: float) -> bytes:
    """把 `training_dparams_readout` 副本 payload 的第 index 个 float32 换成 value。"""
    meta, _ = parse_raw_bytes(raw_bytes, "mutate")
    if meta["format"] != "rgba32_sfloat" or (meta["width"], meta["height"]) != (3, 1) \
            or meta["payloadBytes"] != 48:
        raise CheckError("mutate_readout_float: 只接受 rgba32_sfloat 3x1/48B readout")
    if not 0 <= index < 12:
        raise CheckError(f"mutate_readout_float: index {index} 越界（0..11）")
    buf = bytearray(raw_bytes)
    struct.pack_into("<f", buf, RAW_HEADER_BYTES + 4 * index, value)
    return bytes(buf)


# ── 纯验收函数（真跑与 selftest 共用；输入 = imgqa 报告 JSON dict）──────────────────────
def sharpness_chain_factor(sharpness: float) -> float:
    """dL/dsharp = dL/d rcasConfig[0] * 2*ln2 * exp2(2*sharpness - 2)（与 C++ 同式）。"""
    return 2.0 * math.log(2.0) * math.exp2(2.0 * sharpness - 2.0)


def validate_report(report: dict, tunables: dict[str, float],
                    expected_zeros: dict[str, str] | None = None,
                    required_attachments: list[str] | None = None,
                    required_nonzero: list[str] | None = None) -> list[str]:
    """报告 JSON 的全部验收断言（返回错误串列表；空 = 通过）。"""
    errors: list[str] = []
    if expected_zeros is None:
        expected_zeros = STRUCTURAL_ZERO_EXPECT
    if required_attachments is None:
        required_attachments = REQUIRED_REPORT_ATTACHMENTS
    if required_nonzero is None:
        required_nonzero = REQUIRED_NONZERO_ATTACHMENTS
    if not isinstance(report, dict):
        return ["报告根不是对象"]
    if report.get("frame") != ANCHOR_FRAME:
        errors.append(f"report.frame={report.get('frame')!r} ≠ 锚点 {ANCHOR_FRAME}")

    summary = report.get("summary")
    if not isinstance(summary, dict):
        return errors + ["报告缺 summary 对象"]
    want_summary = {"ok": True, "active": 4, "structuralZero": 2, "unreachable": 0,
                    "declaredZeroButNonzero": 0, "undeclaredZero": 0, "nonFinite": 0,
                    "readoutTailZero": True}
    for key, want in want_summary.items():
        if summary.get(key) != want:
            errors.append(f"summary.{key}={summary.get(key)!r} ≠ {want!r}")

    readout = report.get("readout", {})
    values = readout.get("values") if isinstance(readout, dict) else None
    if not isinstance(values, list) or len(values) != 12:
        errors.append("readout.values 缺失或长度 ≠ 12")
    elif readout.get("tailZero") is not True:
        errors.append("readout.tailZero 不是 true")
    elif any(v != 0.0 for v in values[6:12]):
        errors.append(f"readout.values[6..11] 含非零: {values[6:12]!r}")

    params = report.get("params")
    if not isinstance(params, list) or len(params) != len(PARAM_EXPECT):
        errors.append(f"params 条数 {len(params) if isinstance(params, list) else None} ≠ "
                      f"{len(PARAM_EXPECT)}")
        params = []
    by_name: dict[str, dict] = {}
    for entry in params:
        if isinstance(entry, dict) and isinstance(entry.get("name"), str):
            by_name[entry["name"]] = entry
    errors.extend(validate_params(by_name, tunables, expected_zeros, values))
    errors.extend(validate_structural_zeros(report.get("structuralZeros"), expected_zeros))
    errors.extend(validate_attachments(report.get("attachments"), required_attachments,
                                       required_nonzero))
    return errors


def validate_params(by_name: dict[str, dict], tunables: dict[str, float],
                    expected_zeros: dict[str, str], readout_values) -> list[str]:
    errors: list[str] = []
    if set(by_name) != set(PARAM_EXPECT):
        errors.append(f"params 名字集合 {sorted(by_name)} ≠ {sorted(PARAM_EXPECT)}")
        return errors
    for name, idx in PARAM_EXPECT.items():
        entry = by_name[name]
        if entry.get("gradFieldIndex") != idx:
            errors.append(f"{name}.gradFieldIndex={entry.get('gradFieldIndex')!r} ≠ {idx}")
    # 结构零参数：状态 structuralZero + 语义梯度恰 0.0 + 声明口径匹配 expected_zeros
    for name, kind_expected in expected_zeros.items():
        entry = by_name.get(name)
        if entry is None:
            errors.append(f"params 缺结构零参数 {name}")
            continue
        if entry.get("status") != "structuralZero":
            errors.append(f"{name}.status={entry.get('status')!r} ≠ 'structuralZero'")
        if entry.get("structuralZero") != kind_expected:
            errors.append(f"{name}.structuralZero={entry.get('structuralZero')!r} ≠ "
                          f"{kind_expected!r}（错结构零声明/口径漂移）")
        sem = entry.get("semanticGradient")
        if not (isinstance(sem, (int, float)) and float(sem) == 0.0):
            errors.append(f"{name}.semanticGradient={sem!r} ≠ 0.0（结构零参数量到非零）")
        if entry.get("violation") not in (False, None):
            errors.append(f"{name}.violation={entry.get('violation')!r} 应为 false")
    # 4 个 active 参数：状态 active + 语义梯度有限且 != 0
    for name in ACTIVE_EXPECT:
        entry = by_name.get(name)
        if entry is None:
            errors.append(f"params 缺 active 参数 {name}")
            continue
        if entry.get("status") != "active":
            errors.append(f"{name}.status={entry.get('status')!r} ≠ 'active'")
        sem = entry.get("semanticGradient")
        if not isinstance(sem, (int, float)) or not math.isfinite(float(sem)):
            errors.append(f"{name}.semanticGradient={sem!r} 非有限")
        elif float(sem) == 0.0:
            errors.append(f"{name}.semanticGradient 恒 0（应为 active）")
        if entry.get("structuralZero") != "none":
            errors.append(f"{name}.structuralZero={entry.get('structuralZero')!r} ≠ 'none'")
    # 非结构零参数名集合必须精确 = expected_zeros 的补
    unexpected_zero = set(by_name) - set(ACTIVE_EXPECT) - set(expected_zeros)
    if unexpected_zero:
        errors.append(f"params 出现计划外参数 {sorted(unexpected_zero)}")
    # sharpness 语义梯度闭式
    sharp = by_name.get("sharpness")
    if sharp is not None:
        raw = sharp.get("rawGradient")
        sem = sharp.get("semanticGradient")
        sharp_value = float(tunables["sharpness"])
        if isinstance(raw, (int, float)) and isinstance(sem, (int, float)):
            expected = float(raw) * sharpness_chain_factor(sharp_value)
            tol = SHARPNESS_REL_TOL * max(1.0, abs(expected))
            if abs(float(sem) - expected) > tol:
                errors.append(f"sharpness 语义梯度 {sem!r} 与 raw*链式因子 {expected!r} "
                              f"不符（tol={tol!r}）")
        else:
            errors.append("sharpness rawGradient/semanticGradient 非数字")
    # readout 值 ↔ params rawGradient 同源对账（gradFieldIndex 读对槽）
    if isinstance(readout_values, list) and len(readout_values) == 12:
        for name, idx in PARAM_EXPECT.items():
            raw = by_name[name].get("rawGradient")
            if isinstance(raw, (int, float)) and float(raw) != float(readout_values[idx]):
                errors.append(f"{name}.rawGradient={raw!r} ≠ readout[{idx}]="
                              f"{readout_values[idx]!r}")
    return errors


def validate_structural_zeros(entries, expected_zeros: dict[str, str]) -> list[str]:
    errors: list[str] = []
    if not isinstance(entries, list):
        return ["报告缺 structuralZeros 数组"]
    names = [e.get("name") for e in entries if isinstance(e, dict)]
    if sorted(names) != sorted(expected_zeros.keys()):
        errors.append(f"structuralZeros 名单 {sorted(names)} ≠ "
                      f"{sorted(expected_zeros)}")
        return errors
    for entry in entries:
        name = entry.get("name")
        if entry.get("kind") != expected_zeros.get(name):
            errors.append(f"structuralZeros[{name}].kind={entry.get('kind')!r} ≠ "
                          f"{expected_zeros.get(name)!r}")
        if entry.get("status") != "structuralZero":
            errors.append(f"structuralZeros[{name}].status={entry.get('status')!r} ≠ "
                          "'structuralZero'")
        sem = entry.get("semanticGradient")
        if not (isinstance(sem, (int, float)) and float(sem) == 0.0):
            errors.append(f"structuralZeros[{name}].semanticGradient={sem!r} ≠ 0.0")
        if not isinstance(entry.get("reason"), str) or not entry.get("reason"):
            errors.append(f"structuralZeros[{name}] 缺 reason（原因分类不可为空）")
    return errors


def validate_attachments(entries, required: list[str], required_nonzero: list[str]) -> list[str]:
    errors: list[str] = []
    if not isinstance(entries, list) or not entries:
        return ["报告缺 attachments 数组"]
    by_name = {e.get("name"): e for e in entries if isinstance(e, dict)}
    for name in required:
        entry = by_name.get(name)
        if entry is None:
            errors.append(f"attachments 缺请求浮点附件 {name}")
            continue
        pixels = entry.get("pixels")
        if not isinstance(pixels, int) or pixels <= 0:
            errors.append(f"attachments[{name}].pixels={pixels!r} 应 > 0")
        if entry.get("nonFinitePixels") != 0:
            errors.append(f"attachments[{name}].nonFinitePixels="
                          f"{entry.get('nonFinitePixels')!r} ≠ 0")
    for name in required_nonzero:
        entry = by_name.get(name)
        if entry is None:
            continue
        l2 = entry.get("l2Norm")
        if not isinstance(l2, (int, float)) or not math.isfinite(float(l2)):
            errors.append(f"attachments[{name}].l2Norm={l2!r} 非有限")
        elif float(l2) <= 0.0:
            errors.append(f"attachments[{name}].l2Norm={l2!r} 应 > 0")
    for entry in entries:
        if not isinstance(entry, dict):
            continue
        for key in ("l1Norm", "l2Norm", "maxAbs", "meanAbs"):
            v = entry.get(key)
            if not isinstance(v, (int, float)) or not math.isfinite(float(v)):
                errors.append(f"attachments[{entry.get('name')}].{key}={v!r} 非有限")
                break
    return errors


def verify_determinism(determinism: dict) -> list[str]:
    """两跑确定性判据（selftest 反锚复用）。"""
    errors: list[str] = []
    for key in ("bitwiseReadback", "bitwiseReport"):
        if determinism.get(key) is not True:
            errors.append(f"determinism.{key}={determinism.get(key)!r} 应为 true")
    return errors


def verify_state_passes(pass_names: list[str]) -> list[str]:
    return [f"/state 图里缺训练 pass '{w}'" for w in EXPECTED_TRAINING_PASSES
            if w not in pass_names]


def verify_state_tunables(state_tunables: dict, tunables: dict[str, float]) -> list[str]:
    errors = []
    for snake, camel in STATE_TUNABLE_KEYS.items():
        want = float(tunables[snake])
        got = state_tunables.get(camel)
        if not isinstance(got, (int, float)):
            errors.append(f"/state fsr.tunables.{camel} 缺失/非数字: {got!r}")
        elif abs(float(got) - want) > 1e-6 * max(1.0, abs(want)):
            errors.append(f"/state fsr.tunables.{camel}={got!r} ≠ staging 写入 {want!r}"
                          "（fsr.tunables 热同步没生效？）")
    return errors


# ── 数据集 / staging / 引擎运行 ──────────────────────────────────────────────────────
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


def insert_tunables(runtime_path: Path, tunables: dict[str, float]) -> None:
    """在 staging runtime.lua 的 fsr 块里直写 `tunables = { ... }` 表（6 旋钮）。"""
    text = runtime_path.read_text(encoding="utf-8")
    if "tunables = {" in text:
        raise CheckError(f"{runtime_path} 已有 tunables 表（staging 不干净）")
    m = re.search(r"^([ \t]*)fsr = \{\s*$", text, re.M)
    if not m:
        raise CheckError(f"{runtime_path} 找不到 fsr = {{ 块（staging 模板变了）")
    indent = m.group(1) + "    "
    fields = ", ".join(f"{k} = {float(v):.17g}" for k, v in tunables.items())
    insert = f"{indent}tunables = {{ {fields} }},\n"
    pos = m.end() + 1
    runtime_path.write_text(text[:pos] + insert + text[pos:], encoding="utf-8")


def stage_training_configs(dataset: Path, port: int) -> None:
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
    insert_tunables(rt_path, TUNABLES)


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
            regress._wait_rpc(port, proc, 120, log_hint=str(log_path))
            rpc_alive = True
            reply = smoke.rpc(port, "/readback",
                              {"dir": str(out_dir), "prefix": "sens_",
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
    state_path = OUT / f"state_{tag}.json"
    state_path.write_text(json.dumps(state, indent=2), encoding="utf-8")
    manifest_path = Path(reply["manifest"])
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    by_name = {a["name"]: out_dir / a["file"] for a in manifest["attachments"]}
    missing = [w for w in READBACK_ATTACHMENTS if w not in by_name]
    if missing:
        raise CheckError(f"{tag}: /readback 缺附件 {missing}（manifest={manifest_path}）")
    caps = state.get("capabilities", {})
    pass_names = [p.get("name") for p in caps.get("passes", []) if isinstance(p, dict)]
    return {"tag": tag, "log": str(log_path), "state": str(state_path),
            "manifest": str(manifest_path),
            "shas": {n: sha256_bytes(by_name[n].read_bytes()) for n in READBACK_ATTACHMENTS},
            "by_name": by_name, "passes": pass_names, "reply_frame": reply.get("frame"),
            "state_tunables": state.get("fsr", {}).get("tunables", {})}


def run_imgqa(tag: str, readback_dir: Path, state_path: Path, json_path: Path,
              log_path: Path) -> tuple[int, str, dict | None]:
    if not IMGQA.is_file():
        raise CheckError(f"缺 imgqa 二进制：{IMGQA}（先 `just imgqa` 或 "
                         "`cmake --build build --target imgqa`）")
    cmd = [str(IMGQA), "sensitivity-report", "--readback", str(readback_dir),
           "--state", str(state_path), "--json", str(json_path)]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    log_path.write_text(f"$ {' '.join(cmd)}\n[rc={proc.returncode}]\n{proc.stdout}"
                        f"{proc.stderr}", encoding="utf-8")
    report = None
    if json_path.is_file():
        report = json.loads(json_path.read_text(encoding="utf-8"))
    return proc.returncode, proc.stdout + proc.stderr, report


def copy_readback_dir(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def mutate_readback_readout(dir_path: Path, index: int, value: float) -> Path:
    manifest = json.loads((dir_path / "manifest.json").read_text(encoding="utf-8"))
    entry = next((a for a in manifest["attachments"]
                  if a["name"] == "training_dparams_readout"), None)
    if entry is None:
        raise CheckError(f"{dir_path} manifest 里没有 training_dparams_readout")
    path = dir_path / entry["file"]
    path.write_bytes(mutate_readout_float(path.read_bytes(), index, value))
    return path


# ── 反锚 ─────────────────────────────────────────────────────────────────────────────
def bad_adjoint_anchors(base_run: dict, state_path: Path) -> tuple[dict, list[str]]:
    """两种坏 adjoint（改副本 readout 的 readout[2]/readout[1]）必须被报告抓到（rc=1）。"""
    errors: list[str] = []
    results: dict = {}
    specs = [
        ("bad_zero", 2, 0.0, "shading_change_scale", "undeclaredZero", "VIOLATION shading_change_scale"),
        ("bad_react_nonzero", 1, 0.25, "reactiveness_scale", "declaredZeroButNonzero",
         "VIOLATION reactiveness_scale"),
    ]
    for tag, index, value, param, want_status, want_msg in specs:
        readback_dir = OUT / tag
        copy_readback_dir(OUT / "run_base", readback_dir)
        mutate_readback_readout(readback_dir, index, value)
        json_path = OUT / f"{tag}_report.json"
        log_path = OUT / "logs" / f"imgqa_{tag}.log"
        log_path.parent.mkdir(parents=True, exist_ok=True)
        rc, text, report = run_imgqa(tag, readback_dir, state_path, json_path, log_path)
        item = {"rc": rc, "report": str(json_path), "log": str(log_path),
                "mutated": {"index": index, "value": value, "param": param},
                "stdoutHasViolation": want_msg in text}
        if rc != 1:
            errors.append(f"{tag}: imgqa rc={rc} ≠ 1（坏 adjoint 必须被报告抓到）")
        if report is None:
            errors.append(f"{tag}: imgqa 未写报告 JSON")
            results[tag] = item
            continue
        summary = report.get("summary", {})
        entry = next((p for p in report.get("params", [])
                      if isinstance(p, dict) and p.get("name") == param), None)
        item["summaryOk"] = summary.get("ok")
        item["status"] = entry.get("status") if entry else None
        item["declaredZeroButNonzero"] = summary.get("declaredZeroButNonzero")
        if summary.get("ok") is not False:
            errors.append(f"{tag}: summary.ok={summary.get('ok')!r} 应为 false")
        if entry is None or entry.get("status") != want_status:
            errors.append(f"{tag}: {param}.status="
                          f"{entry.get('status') if entry else None!r} ≠ {want_status!r}")
        if not item["stdoutHasViolation"]:
            errors.append(f"{tag}: stdout 未打印 {want_msg!r}")
        if tag == "bad_react_nonzero" and summary.get("declaredZeroButNonzero") != 1:
            errors.append(f"{tag}: summary.declaredZeroButNonzero="
                          f"{summary.get('declaredZeroButNonzero')!r} ≠ 1")
        results[tag] = item
    return results, errors


def cross_check_old_lowres() -> dict:
    """与既有 lowres 夹具的结构性零口径交叉（旧产物不存在则跳过并记录）。"""
    if not OLD_LOWRES_READINGS.is_file():
        return {"available": False, "note": f"{OLD_LOWRES_READINGS} 不存在，跳过交叉口径"}
    try:
        old = json.loads(OLD_LOWRES_READINGS.read_text(encoding="utf-8"))
        runs = old.get("runs", {})
        react_zero = all(float(r["dparams"][1]) == 0.0 for r in runs.values())
        added_zero = all(float(r["dparams"][3]) == 0.0 for r in runs.values())
    except (OSError, json.JSONDecodeError, KeyError, TypeError, ValueError) as exc:
        return {"available": True, "error": f"旧读物读取/解析失败: {exc}"}
    return {"available": True, "path": str(OLD_LOWRES_READINGS),
            "reactivenessScaleAlwaysZero": react_zero,
            "accumulationAddedPerFrameAlwaysZero": added_zero,
            "runs": len(runs),
            "consistent": react_zero and added_zero}


# ── 真跑主流程 ───────────────────────────────────────────────────────────────────────
def summarize_attachments(report: dict) -> dict:
    out = {}
    for entry in report.get("attachments", []):
        if not isinstance(entry, dict):
            continue
        out[entry.get("name")] = {
            "format": entry.get("format"), "width": entry.get("width"),
            "height": entry.get("height"), "channels": entry.get("channels"),
            "pixels": entry.get("pixels"), "nonzeroPixels": entry.get("nonzeroPixels"),
            "nonFinitePixels": entry.get("nonFinitePixels"),
            "l1Norm": entry.get("l1Norm"), "l2Norm": entry.get("l2Norm"),
            "maxAbs": entry.get("maxAbs"), "meanAbs": entry.get("meanAbs"),
        }
    return out


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    if not IMGQA.is_file():
        raise CheckError(f"缺 imgqa 二进制：{IMGQA}（先 `just imgqa` 或 "
                         "`cmake --build build --target imgqa`）")
    (OUT / "logs").mkdir(parents=True, exist_ok=True)
    dataset = OUT / "dataset"
    write_dataset(dataset, WIDTH, HEIGHT)

    # 1) base 跑
    port_base = smoke.pick_rpc_port()
    stage_training_configs(dataset, port_base)
    base = run_once("base", dataset, port_base, OUT / "logs" / "engine_base.log",
                    OUT / "run_base")
    errors = verify_state_passes(base["passes"]) + \
        verify_state_tunables(base["state_tunables"], TUNABLES)
    if errors:
        raise CheckError("base: " + "；".join(errors))

    # 2) imgqa 报告
    report_path = OUT / "report.json"
    rc, stdout, report = run_imgqa("base", OUT / "run_base", Path(base["state"]),
                                   report_path, OUT / "logs" / "imgqa_base.log")
    if rc != 0 or report is None:
        raise CheckError(f"imgqa sensitivity-report rc={rc}（报告 ok=false 或输入非法）\n"
                         f"{stdout.strip()[:2000]}")
    report_errors = validate_report(report, TUNABLES)
    if report_errors:
        raise CheckError("报告验收失败：" + "；".join(report_errors))

    # 3) 确定性：同配置独立进程再跑一遍（换 port）
    port_dup = smoke.pick_rpc_port()
    stage_training_configs(dataset, port_dup)
    dup = run_once("dup", dataset, port_dup, OUT / "logs" / "engine_dup.log",
                   OUT / "run_dup")
    dup_state_errors = verify_state_passes(dup["passes"]) + \
        verify_state_tunables(dup["state_tunables"], TUNABLES)
    if dup_state_errors:
        raise CheckError("dup: " + "；".join(dup_state_errors))
    report_dup_path = OUT / "report_dup.json"
    rc_dup, stdout_dup, report_dup = run_imgqa("dup", OUT / "run_dup", Path(dup["state"]),
                                               report_dup_path,
                                               OUT / "logs" / "imgqa_dup.log")
    if rc_dup != 0 or report_dup is None:
        raise CheckError(f"dup imgqa sensitivity-report rc={rc_dup}")
    bitwise_readback = all(base["shas"][k] == dup["shas"][k] for k in READBACK_ATTACHMENTS)
    bitwise_report = report_path.read_bytes() == report_dup_path.read_bytes()
    determinism = {"bitwiseReadback": bitwise_readback, "bitwiseReport": bitwise_report}

    # 4) 反锚：坏 adjoint（报告抓到）
    neg, neg_errors = bad_adjoint_anchors(base, Path(base["state"]))
    # 5) 交叉口径
    cross = cross_check_old_lowres()
    det_errors = verify_determinism(determinism)

    params_read = {p["name"]: {"gradFieldIndex": p["gradFieldIndex"],
                               "rawGradient": p["rawGradient"],
                               "semanticGradient": p["semanticGradient"],
                               "status": p["status"], "structuralZero": p["structuralZero"],
                               "reason": p["reason"]}
                   for p in report["params"]}
    readings = {
        "width": WIDTH, "height": HEIGHT, "renderScale": RENDER_SCALE,
        "frameYaw": FRAME_YAW, "anchorFrame": ANCHOR_FRAME,
        "frame": report.get("frame"),
        "tunables": TUNABLES,
        "stateTunables": base["state_tunables"],
        "reportPath": str(report_path),
        "reportDupPath": str(report_dup_path),
        "summary": report["summary"],
        "params": params_read,
        "structuralZeros": report["structuralZeros"],
        "readout": report["readout"],
        "attachments": summarize_attachments(report),
        "determinism": determinism,
        "negativeAnchors": {
            "badAdjoint": neg,
            "wrongStructuralZeroDeclaration": {
                "caughtBy": "tests/test_sensitivity_report.cppm 用例 "
                            "`sensitivity_report: 反锚 1（错结构零声明 → undeclaredZero / "
                            "declaredZeroButNonzero）`（真 upscaleBackwardCompletenessSpecs() "
                            "拷贝 structuralZero none↔defaultZeroInput 变异）",
                "andScriptSelftest": "validate_report 对错声明报告的反锚（--selftest）",
            },
            "selftest": "见 --selftest 日志",
        },
        "crossCheckLowres": cross,
        "shas": base["shas"],
        "logs": {"engineBase": base["log"], "engineDup": dup["log"],
                 "stateBase": base["state"], "stateDup": dup["state"],
                 "imgqaBase": str(OUT / "logs" / "imgqa_base.log"),
                 "imgqaDup": str(OUT / "logs" / "imgqa_dup.log"),
                 "manifestBase": base["manifest"], "manifestDup": dup["manifest"]},
    }
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")

    print(f"[training_sensitivity_check] tunables={TUNABLES} frame_yaw={FRAME_YAW} "
          f"anchor={ANCHOR_FRAME} frame={report['frame']}")
    for name in PARAM_EXPECT:
        p = params_read[name]
        print(f"[training_sensitivity_check]   {name:<30} {p['status']:<16} "
              f"semantic={p['semanticGradient']:.9g} raw={p['rawGradient']:.9g}")
    for name in REQUIRED_REPORT_ATTACHMENTS:
        a = readings["attachments"].get(name, {})
        print(f"[training_sensitivity_check]   attachment {name:<30} "
              f"pixels={a.get('pixels')} l2={a.get('l2Norm', 0.0):.6g} "
              f"maxAbs={a.get('maxAbs', 0.0):.6g} nonzero={a.get('nonzeroPixels')} "
              f"nonFinite={a.get('nonFinitePixels')}")
    print(f"[training_sensitivity_check] 确定性: bitwiseReadback={bitwise_readback} "
          f"bitwiseReport={bitwise_report}")
    for tag, item in neg.items():
        print(f"[training_sensitivity_check] 反锚 {tag}: rc={item.get('rc')} "
              f"status={item.get('status')} summaryOk={item.get('summaryOk')}")
    print(f"[training_sensitivity_check] 旧夹具交叉: {cross}")
    all_errors = neg_errors + det_errors
    if cross.get("available") and cross.get("error"):
        all_errors.append(cross["error"])
    if cross.get("available") and cross.get("consistent") is False:
        all_errors.append("旧 lowres 夹具结构性零口径与本夹具不一致（交叉校验红）")
    if all_errors:
        raise CheckError("；".join(all_errors))
    print(f"[training_sensitivity_check] PASS 读数 → {OUT / 'readings.json'}")
    return 0


# ── selftest（纯 CPU）────────────────────────────────────────────────────────────────
def synthetic_report() -> dict:
    """按 TUNABLES 构造一份自洽报告（阳性锚；反锚在各用例里就地改坏）。"""
    sharp_raw = 0.012
    sharp_sem = sharp_raw * sharpness_chain_factor(TUNABLES["sharpness"])
    readout = [0.0011, 0.0, 0.0025, 0.0, 0.0033, sharp_raw, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
    sem = {"velocity_factor": readout[0], "reactiveness_scale": 0.0,
           "shading_change_scale": readout[2], "accumulation_added_per_frame": 0.0,
           "min_disocclusion_accumulation": readout[4], "sharpness": sharp_sem}
    params = []
    for name, idx in PARAM_EXPECT.items():
        zero_kind = STRUCTURAL_ZERO_EXPECT.get(name, "none")
        params.append({
            "name": name, "gradFieldIndex": idx, "structuralZero": zero_kind,
            "reason": "synthetic" if zero_kind != "none" else "",
            "rawGradient": readout[idx], "semanticGradient": sem[name],
            "reachability": {"forward": True, "adjoint": True, "seeds": True,
                             "missingPasses": []},
            "status": "structuralZero" if zero_kind != "none" else "active",
            "violation": False,
        })
    structural_zeros = [{"name": n, "kind": STRUCTURAL_ZERO_EXPECT[n],
                         "reason": "synthetic", "semanticGradient": 0.0,
                         "status": "structuralZero"} for n in STRUCTURAL_ZERO_EXPECT]
    attachments = []
    for name in REQUIRED_REPORT_ATTACHMENTS:
        l2 = 0.0 if name in ("training_accum_dluma_local", "training_accum_dluma",
                             "training_instability_dmask") else 0.5
        attachments.append({"name": name, "format": "rgba32_sfloat", "width": 3,
                            "height": 1, "channels": 4, "pixels": 3,
                            "nonFinitePixels": 0, "nonzeroPixels": 3, "l1Norm": l2,
                            "l2Norm": l2, "maxAbs": l2, "meanAbs": 0.1,
                            "contributionMap": True})
    return {"frame": ANCHOR_FRAME, "params": params, "structuralZeros": structural_zeros,
            "summary": {"ok": True, "active": 4, "structuralZero": 2, "unreachable": 0,
                        "declaredZeroButNonzero": 0, "undeclaredZero": 0, "nonFinite": 0,
                        "readoutTailZero": True},
            "readout": {"values": readout, "tailZero": True},
            "attachments": attachments}


def selftest() -> int:
    positives = 0
    negatives = 0
    # ── 阳性 1：KDXRAW01 读写 roundtrip（rgba32_sfloat / r32_sfloat）──
    payload = struct.pack("<12f", *[float(i) for i in range(12)])
    raw = pack_raw(3, 1, "rgba32_sfloat", payload)
    meta, back = parse_raw_bytes(raw)
    if (meta["width"], meta["height"], meta["format"], meta["bytesPerPixel"]) != \
            (3, 1, "rgba32_sfloat", 16) or back != payload:
        raise CheckError("selftest 阳性失败：KDXRAW01 roundtrip")
    r32 = pack_raw(4, 2, "r32_sfloat", b"\0" * (4 * 2 * 4))
    m32, b32 = parse_raw_bytes(r32)
    if (m32["format"], m32["bytesPerPixel"], m32["payloadBytes"]) != ("r32_sfloat", 4, 32) \
            or len(b32) != 32:
        raise CheckError("selftest 阳性失败：r32_sfloat roundtrip")
    positives += 1
    # ── 阳性 2：payload 变异（readout[2]=0.0 / readout[1]=0.25）落位正确 ──
    mutated = mutate_readout_float(raw, 2, 0.0)
    _, vals = read_dparams_readout_f32_bytes(mutated)
    if vals[2] != 0.0 or vals[0] != 0.0 or vals[5] != 5.0:
        raise CheckError(f"selftest 阳性失败：payload 变异写错槽位 {vals}")
    mutated2 = mutate_readout_float(raw, 1, 0.25)
    _, vals2 = read_dparams_readout_f32_bytes(mutated2)
    if vals2[1] != 0.25:
        raise CheckError(f"selftest 阳性失败：readout[1] 变异未生效 {vals2}")
    positives += 1
    # ── 阳性 3：validate_report 阳性（合成自洽报告）──
    report = synthetic_report()
    errs = validate_report(report, TUNABLES)
    if errs:
        raise CheckError(f"selftest 阳性报告被判红: {errs}")
    positives += 1
    # ── 阳性 4：verify_determinism 阳性 ──
    if verify_determinism({"bitwiseReadback": True, "bitwiseReport": True}):
        raise CheckError("selftest 阳性失败：确定性双 true 被判红")
    positives += 1

    # ── 反锚（每个都必须被拒）──
    def must_reject(what: str, rep: dict, **kwargs) -> None:
        nonlocal negatives
        e = validate_report(rep, kwargs.pop("tunables", TUNABLES), **kwargs)
        if not e:
            raise CheckError(f"selftest 反锚失败：{what} 没被判红")
        negatives += 1

    import copy

    def mutated(fn) -> dict:
        r = copy.deepcopy(report)
        fn(r)
        return r

    def _p(rep, name):
        return next(p for p in rep["params"] if p["name"] == name)

    # 反锚 1：错结构零声明 —— reactiveness_scale structuralZero 改成 none（声明丢了）
    def a1(r):
        _p(r, "reactiveness_scale")["structuralZero"] = "none"
    must_reject("错结构零声明（reactiveness_scale 口径改 none）", mutated(a1))
    # 反锚 2：reactiveness_scale status 改成 active（但梯度仍 0）
    def a2(r):
        _p(r, "reactiveness_scale")["status"] = "active"
    must_reject("结构零参数 status 改 active 但梯度 0", mutated(a2))
    # 反锚 3：结构零参数量到非零（声明说零、梯度 0.25）
    def a3(r):
        _p(r, "reactiveness_scale")["semanticGradient"] = 0.25
        _p(r, "reactiveness_scale")["rawGradient"] = 0.25
    must_reject("结构零参数语义梯度非 0（declaredZeroButNonzero）", mutated(a3))
    # 反锚 4：手写 expected zeros 改错（口径换成 k1NextFrameOnly）
    wrong_zeros = {"reactiveness_scale": "k1NextFrameOnly",
                   "accumulation_added_per_frame": "defaultZeroInput"}
    must_reject("手写 expected zeros 改错", report, expected_zeros=wrong_zeros)
    # 反锚 5：structuralZeros 清单缺一项
    def a5(r):
        r["structuralZeros"] = r["structuralZeros"][:-1]
    must_reject("structuralZeros 缺一项", mutated(a5))
    # 反锚 6：active 数量不对（summary.active=3）
    def a6(r):
        r["summary"]["active"] = 3
    must_reject("summary.active=3", mutated(a6))
    # 反锚 7：summary.ok=false
    def a7(r):
        r["summary"]["ok"] = False
    must_reject("summary.ok=false", mutated(a7))
    # 反锚 8：sharpness 语义梯度不符（直接抄 raw）
    def a8(r):
        _p(r, "sharpness")["semanticGradient"] = _p(r, "sharpness")["rawGradient"]
    must_reject("sharpness 语义梯度与链式因子不符", mutated(a8))
    # 反锚 9：active 参数语义梯度 0
    def a9(r):
        _p(r, "velocity_factor")["semanticGradient"] = 0.0
        _p(r, "velocity_factor")["rawGradient"] = 0.0
        r["readout"]["values"][0] = 0.0
    must_reject("active 参数语义梯度 0", mutated(a9))
    # 反锚 10：attachment 缺项
    def a10(r):
        r["attachments"] = [a for a in r["attachments"]
                            if a["name"] != "training_accum_dmask_local"]
    must_reject("attachment 缺 training_accum_dmask_local", mutated(a10))
    # 反锚 11：attachment nonFinitePixels 非 0
    def a11(r):
        r["attachments"][0]["nonFinitePixels"] = 1
    must_reject("attachment nonFinitePixels=1", mutated(a11))
    # 反锚 12：要求非零的附件 l2Norm=0
    def a12(r):
        next(a for a in r["attachments"] if a["name"] == "training_dloss")["l2Norm"] = 0.0
    must_reject("要求非零附件 l2Norm=0", mutated(a12))
    # 反锚 13：readout tail 非零
    def a13(r):
        r["readout"]["values"][7] = 1.0
        r["readout"]["tailZero"] = False
        r["summary"]["readoutTailZero"] = False
    must_reject("readout tail 非零", mutated(a13))
    # 反锚 14：确定性布尔 false
    for bad_det in ({"bitwiseReadback": False, "bitwiseReport": True},
                    {"bitwiseReadback": True, "bitwiseReport": False}):
        if not verify_determinism(bad_det):
            raise CheckError(f"selftest 反锚失败：确定性布尔 false 没被判红 {bad_det}")
        negatives += 1
    # 反锚 15：report.frame 漂移（state 多跑帧）
    def a15(r):
        r["frame"] = 3
    must_reject("report.frame 漂移（≠2）", mutated(a15))
    # 反锚 16：payload 变异越界 / 坏 magic / 坏单测输入必须拒（不是静默）
    for bad_call, what in (
        (lambda: mutate_readout_float(raw, 12, 1.0), "mutate index 越界"),
        (lambda: parse_raw_bytes(b"BADMAGIC" + raw[8:]), "坏 magic 应拒"),
        (lambda: parse_raw_bytes(raw[:40]), "截断容器应拒"),
    ):
        try:
            bad_call()
        except CheckError:
            negatives += 1
            continue
        raise CheckError(f"selftest 反锚失败：{what} 没被判红")
    print(f"[training_sensitivity_check] selftest PASS（阳性 {positives} + 反锚 {negatives}）")
    return 0


def read_dparams_readout_f32_bytes(raw_bytes: bytes) -> tuple[dict, list[float]]:
    meta, payload = parse_raw_bytes(raw_bytes)
    if meta["format"] != "rgba32_sfloat" or (meta["width"], meta["height"]) != (3, 1) \
            or meta["payloadBytes"] != 48:
        raise CheckError("readout payload 不是 rgba32_sfloat 3x1/48B")
    return meta, list(struct.unpack("<12f", payload))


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
        print(f"[training_sensitivity_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
