#!/usr/bin/env python3
"""training_candidate_check —— 阶段 4 收口 dev-only **候选回灌验证 + 留出序列 A/B + 时域指标**
真 GPU 夹具（stdlib-only）。

判据本体（TBPTT/loss/反向/优化器/候选文本/引擎 `fsr.tunables` 解析与 `/state`）在引擎与
`build/tools/fsr_own_oracle --train` 里；本脚本只做编排/对拍/读数：

  1. 自包含 `gt-dynamic-seq-v1` 序列（train 8 帧 / val 6 帧，320×180，**含 seq-metrics 需要
     的 timing/resolution/phase/idx/stepIndex 字段**），GT = 基线 8 pass 前向
     `out + α·(gt_base − out)`（α=0.05），外置 `gt-split-v1`；
  2. 真 GPU 训练（SGD lr=1.0，`--steps 16` = 4 epoch）：产出候选 Lua 表（`fsr.tunables` 6 键）
     与 checkpoint；记录 train/validation loss（step0 vs final）与每步梯度范数/参数；
     两独立进程确定性（`run_sha`/候选字节/checkpoint 字节）；
  3. **离线留出 A/B（真 GPU 输出）**：`--train --eval-only --eval-dump <dir>` 对 validation
     序列做**连续前向**（帧 0 reset、后续帧携带 history）导出 `frame_%04u.bin`
     （KDXRAW01 rgba16_sfloat，`imgqa seq-metrics --pred` 口径），分别跑：
       · 默认参数（无 init/checkpoint）；
       · 候选参数（**从候选 Lua 表解析 6 键 → `--init-param`**；另跑 `--checkpoint-in` 对照
         证候选表 == checkpoint 参数逐位）；
     `imgqa seq-metrics` 出 `mae/l2/warpL1/flickerExcessL1/frozenGhostShare/updateRatio/
     disoccShare/disoccMae`：验收 = 训练/留出 loss 下降且时域误差指标不退化（主指标严格
     下降；updateRatio 如实记录）；导出的默认帧与独立 `--tbptt --window 6 --dump-dir`
     的 `out_i.bin` 逐字节相同（证明复用同一份真 GPU 前向，不是第二套实现/CPU 抄）；
     两跑导出帧/结果 JSON/候选/checkpoint 逐字节确定性；
  4. **指标真实性反锚**：identity（pred==GT，self 与 pred 拷贝两路）空间/时域误差恰 0、
     updateRatio=1.0；冻结历史（恒定首帧）必被抓 ghosting（`frozenGhostShare` 高、
     `updateRatio` 低）；错帧（交换 2/3 帧）读数显著变化；全零 pred 被"不退化"判据拒；
     候选未生效（pred==default）被"候选确实被消费"判据拒；空目录/缺帧/尺寸不符
     `imgqa seq-metrics` rc=3 fail-fast；
  5. **候选回灌引擎（staging 配置副本，绝不写仓库 `configs/runtime.lua`）**：把候选 6 键
     写入 staging `runtime.lua` 的 `fsr.tunables`（严格域校验，不 clamp；域外直接写 staging
     的反锚 = 引擎启动 fail-fast），起 headless 真引擎：
       · `/state.fsr.tunables` 六字段 == 候选值（f32 位模式）；默认配置 == `FsrTuning{}`；
       · 同确定性场景默认 vs 候选 `upscale_out` raw 回读 + `/shot` PNG 均逐位不同（行为变化
         被引擎真实消费），各自两独立进程逐位确定性；
       · 域外（sharpness=1.5）staging 引擎启动 rc≠0 且日志点名 `fsr.tunables.sharpness`；
       · 候选/导出路径越权（`runtime.lua`）、`--init-param` 域外/非有限在工具层 rc=2；
       · 引擎不改写 staging `runtime.lua`；仓库 `configs/runtime.lua` SHA256 全程未变；
  6. 读数/日志落 `build/training_fixture_candidate/readings.json` + `logs/*.log`。

`--selftest`（纯 CPU，毫秒级）：候选解析/域校验（缺键/未知/重复/NaN/Inf/越界必拒）、
metrics 提取与 identity/improvement/ghosting/错帧/全零/未生效分类正反锚、snake↔camel
`/state` 字段映射与 f32 位比对、staging `tunables` 文本插入模型、seq-metrics manifest 字段模型。

退出码：0 = 全部通过；1 = 任一断言/采集/数值/确定性/反锚失败。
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
import socket
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "build" / "tools" / "fsr_own_oracle"
IMGQA = ROOT / "build" / "tools" / "imgqa" / "imgqa"
EXE = ROOT / "build" / "kdx" / "kdx"
BUILD_KDX = ROOT / "build" / "kdx"
STAGING = BUILD_KDX / ".training_candidate_staging"
OUT = ROOT / "build" / "training_fixture_candidate"
RUNS = OUT / "runs"
LOGS = OUT / "logs"
DATASETS = OUT / "datasets"
SHADER_DIR = ROOT / "build" / "kdx" / "generated_shaders"
RECIPES = SHADER_DIR / "shader_recipes.tsv"
SEED_SRC = ROOT / "tools" / "fsr_own_oracle" / "tbptt_seed_add.comp.slang"
SEED_SPV = OUT / "seed_shaders" / "tbptt_seed_add.comp.spv"
RUNTIME_LUA = ROOT / "configs" / "runtime.lua"

sys.path.insert(0, str(ROOT / "tools"))
import training_tbptt_check as tb  # noqa: E402
import training_optimizer_check as ok  # noqa: E402
import training_temporal_loss_check as base  # noqa: E402
import training_sequence_check as ts  # noqa: E402
import smoke  # noqa: E402
import regress  # noqa: E402
import slang_locator  # noqa: E402

WIDTH, HEIGHT = 320, 180
TRAIN_FRAMES, VAL_FRAMES = 8, 6
K_MAIN, B_MAIN, STRIDE_MAIN = 2, 0, 2
ALPHA = 0.05
LAMBDA = 0.05
SGD_LR = 1.0
SGD_STEPS = 16
SEMANTIC_KEYS = ok.SEMANTIC_KEYS
PARAM_KEYS = ok.PARAM_KEYS
STATE_FIELDS = {
    "sharpness": "sharpness",
    "velocity_factor": "velocityFactor",
    "reactiveness_scale": "reactivenessScale",
    "shading_change_scale": "shadingChangeScale",
    "accumulation_added_per_frame": "accumulationAddedPerFrame",
    "min_disocclusion_accumulation": "minDisocclusionAccumulation",
}
DEFAULT_BY_KEY = {k: ok.DEFAULT_VALUES[i] for i, k in enumerate(SEMANTIC_KEYS)}
METRIC_KEYS = ("mae", "l2", "maxAbs", "warpL1", "flickerExcessL1",
               "frozenGhostShare", "updateRatio", "disoccShare", "disoccMae")

# 主误差指标（"不退化"硬判据）；updateRatio 不是误差量，如实记录不硬判（见 real_run）。
PRIMARY_ERROR_METRICS = ("mae", "l2", "warpL1", "flickerExcessL1", "frozenGhostShare")


class CheckError(RuntimeError):
    pass


def fail(msg: str) -> None:
    raise CheckError(msg)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(Path(path).read_bytes())


def md5_file(path: Path) -> str:
    return hashlib.md5(Path(path).read_bytes()).hexdigest()


# ══════════════════════════════════════════════════════════════ 纯判据（selftest 共用）
def validate_candidate_params(by_key: dict) -> list[str]:
    """候选 6 键域校验（`UpscaleParamSpec` 域；越界/非有限拒，不 clamp）。"""
    errs: list[str] = []
    if set(by_key) != set(PARAM_KEYS):
        errs.append(f"候选键集不符: {sorted(by_key)} ≠ {sorted(PARAM_KEYS)}")
        return errs
    for i, key in enumerate(SEMANTIC_KEYS):
        v = by_key[key]
        if not isinstance(v, (int, float)) or not math.isfinite(float(v)):
            errs.append(f"候选 {key} 非有限: {v!r}")
            continue
        lo, hi = ok.DOMAINS[i]
        if float(v) < lo or float(v) > hi:
            errs.append(f"候选 {key}={v!r} 越出注册表域 [{lo}, {hi}]")
    return errs


def validate_seq_manifest_model(m: dict) -> list[str]:
    """`imgqa seq-metrics` 需要的 manifest 字段模型（selftest 用它验证缺字段判红）。"""
    errs: list[str] = []
    if not isinstance(m, dict):
        return ["manifest 不是对象"]
    if m.get("schema") != "gt-dynamic-seq-v1":
        errs.append("schema ≠ gt-dynamic-seq-v1")
    timing = m.get("timing")
    if not isinstance(timing, dict):
        return errs + ["缺 timing 对象"]
    warm, win = timing.get("warmup"), timing.get("window")
    if not isinstance(warm, int) or not isinstance(win, int) or warm < 0 or win < 0:
        errs.append("timing.warmup/window 非法")
        return errs
    res = m.get("resolution")
    if not isinstance(res, dict):
        return errs + ["缺 resolution 对象"]
    for key in ("output", "render"):
        v = res.get(key)
        if not (isinstance(v, list) and len(v) == 2 and all(isinstance(x, int) for x in v)):
            errs.append(f"resolution.{key} 非法")
    frames = m.get("frames")
    if not isinstance(frames, list):
        return errs + ["缺 frames 数组"]
    if len(frames) != warm + win:
        errs.append(f"frames 条数 {len(frames)} ≠ warmup+window={warm + win}")
    for i, fr in enumerate(frames):
        where = f"frames[{i}]"
        if not isinstance(fr, dict):
            errs.append(f"{where} 不是对象")
            continue
        if fr.get("idx") != i:
            errs.append(f"{where}.idx ≠ 下标（缺帧/错序）")
        if fr.get("phase") not in ("warmup", "window"):
            errs.append(f"{where}.phase 非法")
        if not isinstance(fr.get("stepIndex"), int):
            errs.append(f"{where}.stepIndex 非整数")
        gt = fr.get("gt")
        if not isinstance(gt, dict) or not isinstance(gt.get("file"), str):
            errs.append(f"{where}.gt 缺 file")
        inputs = fr.get("inputs")
        if not isinstance(inputs, dict):
            errs.append(f"{where}.inputs 缺")
            continue
        for name in ("velocity", "depth"):
            e = inputs.get(name)
            if not isinstance(e, dict) or not isinstance(e.get("file"), str):
                errs.append(f"{where}.inputs.{name} 缺 file")
    return errs


def extract_metrics(summary: dict) -> dict:
    """从 seq-metrics JSON 的 `summary.{all,window}` 提取关键指标（缺键即抛）。"""
    if not isinstance(summary, dict):
        raise CheckError("metrics summary 不是对象")
    sp = summary.get("spatial")
    tm = summary.get("temporal")
    if not isinstance(sp, dict) or not isinstance(tm, dict):
        raise CheckError("metrics summary 缺 spatial/temporal")
    out = {
        "mae": float(sp["mae"]),
        "l2": float(sp["l2"]),
        "maxAbs": float(sp["maxAbs"]),
        "warpL1": float(tm["warpL1"]),
        "flickerExcessL1": float(tm["flickerExcessL1"]),
        "frozenGhostShare": float(tm["frozenGhostShare"]),
        "updateRatio": float(tm["updateRatio"]),
        "disoccShare": float(tm["disoccShare"]),
        "disoccMae": float(tm["disoccMae"]),
    }
    for k in METRIC_KEYS:
        if not math.isfinite(out[k]):
            raise CheckError(f"指标 {k} 非有限: {out[k]!r}")
    return out


def check_identity_zero(metrics: dict, *, update_ratio: float = 1.0) -> list[str]:
    """identity（pred==GT）阳性锚：空间/时域误差恰 0、updateRatio 恰 1。"""
    errs: list[str] = []
    for k in ("mae", "l2", "maxAbs", "warpL1", "flickerExcessL1", "frozenGhostShare"):
        if abs(metrics.get(k, float("nan"))) != 0.0:
            errs.append(f"identity {k} 应恰为 0，实际 {metrics.get(k)!r}")
    if abs(metrics.get("updateRatio", float("nan")) - update_ratio) > 1e-12:
        errs.append(f"identity updateRatio 应恰为 1，实际 {metrics.get('updateRatio')!r}")
    return errs


def check_metrics_schema(doc: dict) -> list[str]:
    """seq-metrics JSON 顶层 schema/model 口径核对（缺字段/错 schema 判红）。"""
    errs: list[str] = []
    if doc.get("schema") != "imgqa-seq-metrics-v1":
        errs.append(f"schema={doc.get('schema')!r} ≠ imgqa-seq-metrics-v1")
    if doc.get("report_only") is not True:
        errs.append("report_only 应为 true")
    if doc.get("domain") != "linear_hdr_pre_tonemap_rgb":
        errs.append(f"domain={doc.get('domain')!r} 不符")
    for section in ("all", "window"):
        if section not in doc.get("summary", {}):
            errs.append(f"缺 summary.{section}")
    return errs


def check_candidate_applied(default_shas: list[str], cand_shas: list[str]) -> list[str]:
    """候选确实被消费：至少一帧输出逐位不同（更严：全部帧都变？只要求任一）。"""
    errs: list[str] = []
    if len(default_shas) != len(cand_shas) or not default_shas:
        errs.append(f"帧数不符: {len(default_shas)} vs {len(cand_shas)}")
        return errs
    if default_shas == cand_shas:
        errs.append("候选输出与默认逐位相同（候选未生效/参数失效）")
    return errs


def check_not_degraded(default: dict, cand: dict, *, tol: float = 1e-12) -> tuple[list[str], dict]:
    """验收判据：主误差指标候选 ≤ 默认（严格不退化；容差只防 JSON 打印舍入）。

    返回 (errors, notes)。`updateRatio`/`disoccShare` 只进 notes（前者不是误差量，
    后者几何决定、应逐位相等——相等性单独在 real_run 里硬判）。
    """
    errs: list[str] = []
    notes: dict = {}
    for k in PRIMARY_ERROR_METRICS:
        d, c = float(default[k]), float(cand[k])
        if c > d * (1.0 + tol) + 1e-15:
            errs.append(f"{k} 退化: default={d!r} candidate={c!r} (delta={c - d:+.3g})")
        notes[k] = {"default": d, "candidate": c, "delta": c - d}
    notes["updateRatio"] = {
        "default": default["updateRatio"], "candidate": cand["updateRatio"],
        "delta": cand["updateRatio"] - default["updateRatio"]}
    notes["disoccMae"] = {
        "default": default["disoccMae"], "candidate": cand["disoccMae"],
        "delta": cand["disoccMae"] - default["disoccMae"]}
    return errs, notes


def check_disocc_geometry_invariant(default: dict, cand: dict, identity: dict) -> list[str]:
    errs: list[str] = []
    for other, label in ((cand, "candidate"), (identity, "identity")):
        if abs(other["disoccShare"] - default["disoccShare"]) > 1e-12:
            errs.append(f"{label} disoccShare={other['disoccShare']!r} ≠ default "
                        f"{default['disoccShare']!r}（几何决定量应不变）")
    return errs


def check_frozen_ghosting_caught(metrics: dict) -> list[str]:
    """冻结历史（恒定首帧）必须被抓：frozenGhostShare 高且 updateRatio 低。"""
    errs: list[str] = []
    if metrics["frozenGhostShare"] < 0.1:
        errs.append(f"冻结历史未被 frozenGhostShare 抓住: {metrics['frozenGhostShare']!r} < 0.1")
    if metrics["updateRatio"] > 0.6:
        errs.append(f"冻结历史未被 updateRatio 抓住: {metrics['updateRatio']!r} > 0.6")
    return errs


def check_swapped_frames_caught(default: dict, swapped: dict) -> list[str]:
    """错帧（交换相邻帧）必须让读数显著变化（空间误差或 warpL1 至少 2× 默认）。"""
    errs: list[str] = []
    if not (swapped["mae"] > 2.0 * max(default["mae"], 1e-12)
            or swapped["warpL1"] > 2.0 * max(default["warpL1"], 1e-12)):
        errs.append(f"错帧读数未显著变化: default mae={default['mae']!r} "
                    f"warpL1={default['warpL1']!r} swapped mae={swapped['mae']!r} "
                    f"warpL1={swapped['warpL1']!r}")
    return errs


def check_zero_pred_rejected(default: dict, zero: dict) -> list[str]:
    """全零 pred 必须被"不退化"判据拒（反锚：候选未生效/坏输出不能过）。"""
    errs: list[str] = []
    if not (zero["mae"] > 10.0 * max(default["mae"], 1e-12)):
        errs.append(f"全零 pred 空间误差未爆增: {zero['mae']!r} vs {default['mae']!r}")
    if not (zero["frozenGhostShare"] > 0.9 and zero["updateRatio"] < 0.05):
        errs.append(f"全零 pred 时域读数不符（应 frozen≈1/update≈0）: "
                    f"frozen={zero['frozenGhostShare']!r} update={zero['updateRatio']!r}")
    degrade_errs, _ = check_not_degraded(default, zero)
    if not degrade_errs:
        errs.append("全零 pred 通过了不退化判据（判据失效）")
    return errs


def check_state_tunables(state: dict, expected_by_key: dict) -> list[str]:
    """`/state.fsr.tunables` 六字段 == 期望候选（f32 位模式比较）。"""
    errs: list[str] = []
    tun = state.get("fsr", {}).get("tunables")
    if not isinstance(tun, dict):
        return [f"/state 缺 fsr.tunables: state.fsr={state.get('fsr')!r}"]
    for key in PARAM_KEYS:
        field = STATE_FIELDS[key]
        if field not in tun:
            errs.append(f"/state.fsr.tunables 缺字段 {field}")
            continue
        got = tun[field]
        if not isinstance(got, (int, float)) or not math.isfinite(float(got)):
            errs.append(f"/state.fsr.tunables.{field} 非有限: {got!r}")
            continue
        if ok.bits_of_f32(ok.f32(float(got))) != ok.bits_of_f32(ok.f32(float(expected_by_key[key]))):
            errs.append(f"/state.fsr.tunables.{field}={got!r} ≠ 期望 "
                        f"{expected_by_key[key]!r}")
    return errs


def insert_tunables_text(runtime_text: str, fields: str) -> str:
    """把 `tunables = { <fields> },` 插进 runtime.lua 的 `fsr = {` 块首行（模型可测）。"""
    if "tunables = {" in runtime_text:
        raise CheckError("staging runtime.lua 已有 tunables 表（staging 不干净）")
    m = re.search(r"^([ \t]*)fsr = \{\s*$", runtime_text, re.M)
    if not m:
        raise CheckError("runtime.lua 找不到 `fsr = {` 块（staging 模板变了）")
    indent = m.group(1) + "    "
    insert = f"{indent}tunables = {{ {fields} }},\n"
    return runtime_text[:m.end() + 1] + insert + runtime_text[m.end() + 1:]


def tunables_fields_text(by_key: dict) -> str:
    errs = validate_candidate_params(by_key)
    if errs:
        raise CheckError("；".join(errs))
    return ", ".join(f"{k} = {float(by_key[k])!r}" for k in PARAM_KEYS)


# ══════════════════════════════════════════════════════════════ 数据/执行器编排
def find_slangc() -> Path:
    try:
        return slang_locator.find_slangc(ROOT)
    except FileNotFoundError as exc:
        fail(str(exc))


def compile_seed_shader() -> dict:
    if not RECIPES.exists():
        fail(f"缺 {RECIPES}（先 just config / just build）")
    flags = None
    for line in RECIPES.read_text(encoding="utf-8").splitlines():
        if line.startswith("#COMMON\t"):
            flags = line.split("\t", 1)[1].strip().split()
            break
    if not flags:
        fail("shader_recipes.tsv 缺 #COMMON 行")
    slangc = find_slangc()
    SEED_SPV.parent.mkdir(parents=True, exist_ok=True)
    cmd = [str(slangc), str(SEED_SRC), *flags, "-o", str(SEED_SPV)]
    LOGS.mkdir(parents=True, exist_ok=True)
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    (LOGS / "seed_compile.log").write_text(
        "$ " + " ".join(cmd) + "\n" + (p.stdout or "") + (p.stderr or "")
        + f"\nrc={p.returncode}\n", encoding="utf-8")
    if p.returncode != 0 or not SEED_SPV.is_file():
        fail(f"seed shader 编译失败 rc={p.returncode}（见 {LOGS / 'seed_compile.log'}）")
    return {"slangc": str(slangc), "spv": str(SEED_SPV),
            "sha256": sha256_file(SEED_SPV), "bytes": SEED_SPV.stat().st_size}


def seq_manifest(name: str, n_frames: int) -> dict:
    """完整 `gt-dynamic-seq-v1` manifest（seq-metrics 与 training_dataset 双消费者共用）。"""
    frames = []
    for t in range(n_frames):
        frames.append({
            "idx": t,
            "phase": "window",
            "stepIndex": t,
            "simHash": f"{t:016x}",
            "stateHash": f"{t:016x}",
            "inputs": {
                "color": {"file": f"frames/{t:04d}/inputs/color.bin",
                          "format": "rgba16_sfloat", "width": WIDTH, "height": HEIGHT},
                "scene_hdr": {"file": f"frames/{t:04d}/inputs/scene_hdr.bin",
                              "format": "rgba16_sfloat", "width": WIDTH, "height": HEIGHT},
                "depth": {"file": f"frames/{t:04d}/inputs/depth.bin",
                          "format": "d32_sfloat", "width": WIDTH, "height": HEIGHT},
                "velocity": {"file": f"frames/{t:04d}/inputs/velocity.bin",
                             "format": "rgba16_sfloat", "width": WIDTH, "height": HEIGHT},
            },
            "gt": {"file": f"frames/{t:04d}/gt/gt_scene_hdr.bin",
                   "format": "rgba32_sfloat", "width": WIDTH, "height": HEIGHT},
        })
    return {
        "schema": "gt-dynamic-seq-v1",
        "name": name,
        "created_utc": "2027-01-01T00:00:00Z",
        "hostname": socket.gethostname(),
        "description": "training_candidate_check 自包含合成序列（无外部资产）",
        "seed": 0,
        "timing": {"warmup": 0, "window": n_frames, "total_frames": n_frames,
                   "fixed_hz": 60, "dtSeconds": 1.0 / 60.0, "frameTimeDeltaMs": 16.6,
                   "sim_mode": "deterministic"},
        "resolution": {"output": [WIDTH, HEIGHT], "upscale": [WIDTH, HEIGHT],
                       "render": [WIDTH, HEIGHT], "render_scale": 1.0,
                       "gt_render_scale": 1.0, "gt_render": [WIDTH, HEIGHT]},
        "frames": frames,
    }


def write_seq_dataset(root: Path, frames, name: str) -> None:
    """写完整 gt-dynamic-seq-v1（含 seq-metrics 需要的 manifest 字段）。"""
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    for t, (color, depth, vel, gt) in enumerate(frames):
        d = root / "frames" / f"{t:04d}"
        (d / "inputs").mkdir(parents=True)
        (d / "gt").mkdir(parents=True)
        (root / f"frames/{t:04d}/inputs/color.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba16_sfloat",
                          struct.pack(f"<{len(color)}e", *color)))
        (root / f"frames/{t:04d}/inputs/scene_hdr.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba16_sfloat",
                          struct.pack(f"<{len(color)}e", *color)))
        (root / f"frames/{t:04d}/inputs/depth.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "d32_sfloat", struct.pack(f"<{len(depth)}f", *depth)))
        (root / f"frames/{t:04d}/inputs/velocity.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba16_sfloat", struct.pack(f"<{len(vel)}e", *vel)))
        (root / f"frames/{t:04d}/gt/gt_scene_hdr.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba32_sfloat", struct.pack(f"<{len(gt)}f", *gt)))
    (root / "manifest.json").write_text(
        json.dumps(seq_manifest(name, len(frames)), indent=2), encoding="utf-8")


def scale_gt_dataset(src: Path, dst: Path, out_dump: Path, alpha: float, n: int) -> None:
    """GT = out_dump + alpha*(gt_base - out_dump)（不动输入/速度 ⟹ 前向输出不变）。"""
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)
    for t in range(n):
        meta, pay = base.parse_raw(out_dump / f"out_{t}.bin")
        if (meta["width"], meta["height"]) != (WIDTH, HEIGHT):
            fail(f"out_{t} 尺寸不符")
        out = base.decode_f16(pay)
        _, pay_g = base.parse_raw(src / f"frames/{t:04d}/gt/gt_scene_hdr.bin")
        gt0 = base.decode_f32(pay_g)
        gt: list[float] = []
        for i in range(0, len(out), 4):
            for c in range(3):
                gt.append(out[i + c] + alpha * (gt0[i + c] - out[i + c]))
            gt.append(1.0)
        (dst / f"frames/{t:04d}/gt/gt_scene_hdr.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba32_sfloat", struct.pack(f"<{len(gt)}f", *gt)))


def run_tbptt(tag: str, dataset: Path, *, window: int, lam: float, sharpness: float,
              dump_dir: Path) -> dict:
    out_json = RUNS / f"{tag}_tbptt.json"
    if dump_dir.exists():
        shutil.rmtree(dump_dir)
    dump_dir.mkdir(parents=True)
    cmd = [str(TOOL), "--tbptt", "--dataset", str(dataset),
           "--window", str(window), "--burnin", "0",
           "--lambda", repr(lam), "--sharpness", repr(sharpness),
           "--shader-dir", str(SHADER_DIR), "--seed-spv", str(SEED_SPV),
           "--ablate", "none", "--dump-dir", str(dump_dir), "--out", str(out_json)]
    log_path = LOGS / f"{tag}_tbptt.log"
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    log_path.write_text("$ " + " ".join(cmd) + "\n" + (p.stdout or "")
                        + (p.stderr or "") + f"\nrc={p.returncode}\n", encoding="utf-8")
    if p.returncode != 0:
        fail(f"{tag}: --tbptt rc={p.returncode}（见 {log_path}）")
    d = json.loads(out_json.read_text(encoding="utf-8"))
    if d.get("vvl", {}).get("errors", 1) != 0:
        fail(f"{tag}: --tbptt VVL errors={d['vvl'].get('errors')}")
    d["_log"] = str(log_path)
    return d


def run_train(tag: str, *, data_root: Path, split: Path, optimizer: str = "sgd",
              lr: float = SGD_LR, steps: int = 0, extra: list[str] | None = None,
              init_params: dict | None = None, checkpoint_in: Path | None = None,
              eval_only: bool = False, eval_dump: Path | None = None,
              expect_rc: int = 0, candidate_out: Path | None = None,
              checkpoint_out: Path | None | bool = True, out_json: Path | None = None,
              window: int = K_MAIN, burnin: int = B_MAIN, stride: int | None = None) -> tuple[dict, dict]:
    """跑 `fsr_own_oracle --train`；返回 (result_json|{}, info)。"""
    out_path = out_json or (RUNS / f"{tag}.json")
    cand_path = candidate_out or (RUNS / f"{tag}.lua")
    ck_path = (RUNS / f"{tag}.ckpt") if checkpoint_out is True else checkpoint_out
    if stride is None:
        stride = window
    cmd = [str(TOOL), "--train", "--data-root", str(data_root), "--split", str(split),
           "--window", str(window), "--burnin", str(burnin), "--stride", str(stride),
           "--optimizer", optimizer, "--lr", repr(lr),
           "--shader-dir", str(SHADER_DIR), "--seed-spv", str(SEED_SPV),
           "--ablate", "none", "--out", str(out_path)]
    if steps > 0:
        cmd += ["--steps", str(steps)]
    if eval_only:
        cmd += ["--eval-only"]
    if cand_path is not None:
        cmd += ["--candidate-out", str(cand_path)]
    if ck_path is not None:
        cmd += ["--checkpoint-out", str(ck_path)]
    if checkpoint_in is not None:
        cmd += ["--checkpoint-in", str(checkpoint_in)]
    if eval_dump is not None:
        cmd += ["--eval-dump", str(eval_dump)]
    for key, value in (init_params or {}).items():
        cmd += ["--init-param", f"{key}={value!r}"]
    cmd += [str(x) for x in (extra or [])]
    log_path = LOGS / f"{tag}.log"
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    log_path.write_text("$ " + " ".join(cmd) + "\n" + (p.stdout or "")
                        + (p.stderr or "") + f"\nrc={p.returncode}\n", encoding="utf-8")
    info = {"rc": p.returncode, "log": str(log_path),
            "candidate": str(cand_path) if cand_path is not None else None,
            "checkpoint": str(ck_path) if ck_path is not None else None,
            "out_json": str(out_path), "eval_dump": str(eval_dump) if eval_dump else None}
    if p.returncode != expect_rc:
        fail(f"{tag}: rc={p.returncode} 期望 {expect_rc}（见 {log_path}）")
    if p.returncode != 0:
        return {}, info
    if not out_path.is_file():
        fail(f"{tag}: 未写结果 JSON {out_path}")
    d = json.loads(out_path.read_text(encoding="utf-8"))
    if d.get("vvl", {}).get("errors", 1) != 0:
        fail(f"{tag}: VVL errors={d['vvl'].get('errors')}（见 {log_path}）")
    d["_log"] = str(log_path)
    d["_info"] = info
    return d, info


def run_seq_metrics(tag: str, seq_dir: Path, pred_dir: Path | None, json_path: Path,
                    expect_rc: int = 0) -> tuple[int, dict, str]:
    cmd = [str(IMGQA), "seq-metrics", "--seq", str(seq_dir), "--json", str(json_path)]
    if pred_dir is not None:
        cmd += ["--pred", str(pred_dir)]
    log_path = LOGS / f"{tag}_seq_metrics.log"
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    log_path.write_text("$ " + " ".join(cmd) + "\n" + (p.stdout or "")
                        + (p.stderr or "") + f"\nrc={p.returncode}\n", encoding="utf-8")
    if p.returncode != expect_rc:
        fail(f"{tag}: imgqa seq-metrics rc={p.returncode} 期望 {expect_rc}（见 {log_path}）")
    if p.returncode != 0:
        return p.returncode, {}, str(log_path)
    doc = json.loads(json_path.read_text(encoding="utf-8"))
    return 0, doc, str(log_path)


def summary_window(doc: dict) -> dict:
    return extract_metrics(doc["summary"]["window"])


def summary_all(doc: dict) -> dict:
    return extract_metrics(doc["summary"]["all"])


def dump_frame_shas(dump_dir: Path, n: int) -> list[str]:
    out = []
    for i in range(n):
        p = dump_dir / "val_seq" / f"frame_{i:04d}.bin"
        if not p.is_file():
            fail(f"导出缺帧 {p}")
        out.append(sha256_file(p))
    return out


# ══════════════════════════════════════════════════════════════ 引擎 staging 回灌
def stage_engine_config(port: int, tunables: dict | None) -> None:
    smoke.STAGING = STAGING
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=None, aa="fsr",
                        fsr_temporal=False, fsr_jitter=False, rpc_port=port)
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.realtime", "false")
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.denoise_shape", "false")
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.denoise_split_tail", "false")
    smoke.patch_lua(STAGING / "sim.lua", "mode", '"deterministic"')
    if tunables is not None:
        path = STAGING / "runtime.lua"
        text = insert_tunables_text(path.read_text(encoding="utf-8"),
                                    tunables_fields_text(tunables))
        path.write_text(text, encoding="utf-8")


class EngineSession:
    """一次 headless 引擎进程：起 RPC → 等帧 → /state · /readback · /shot → /quit。"""

    def __init__(self, tag: str, port: int, log_path: Path, out_dir: Path):
        self.tag = tag
        self.port = port
        self.log_path = log_path
        self.out_dir = out_dir
        self.proc: subprocess.Popen | None = None
        self.stream = None
        self.rpc_alive = False

    def __enter__(self):
        if self.out_dir.exists():
            shutil.rmtree(self.out_dir)
        self.out_dir.mkdir(parents=True)
        env = smoke.engine_env(False)
        self.stream = open(self.log_path, "w", encoding="utf-8", errors="replace")
        self.proc = subprocess.Popen([str(EXE)], cwd=BUILD_KDX, env=env,
                                     stdout=self.stream, stderr=subprocess.STDOUT)
        try:
            regress._wait_rpc(self.port, self.proc, 120, log_hint=str(self.log_path))
            self.rpc_alive = True
            regress._wait_frame(self.port, 6, self.proc, 120, poll=0.01, tolerant=True)
        except Exception:
            self._quit()
            raise
        return self

    def __exit__(self, exc_type, exc, tb):
        quit_err = self._quit()
        if exc_type is None and quit_err:
            raise CheckError(f"{self.tag}: {quit_err}")
        return False

    def _quit(self):
        if self.proc is None:
            return None
        try:
            err = smoke.quit_and_wait(self.proc, self.port, self.rpc_alive)
        finally:
            if self.stream:
                self.stream.close()
                self.stream = None
            self.proc = None
        log = self.log_path.read_text(encoding="utf-8", errors="replace")
        err_lines = [ln for ln in log.splitlines() if ln.startswith("[error]")]
        if err_lines and not err:
            err = f"引擎日志有 error 行：{err_lines[0]}"
        return err

    def state(self) -> dict:
        return smoke.rpc(self.port, "/state", None, timeout=30)

    def readback_upscale_out(self, sub: str) -> dict:
        d = self.out_dir / sub
        d.mkdir(parents=True, exist_ok=True)
        reply = smoke.rpc(self.port, "/readback",
                          {"dir": str(d), "prefix": "rb_", "attachments": ["upscale_out"]},
                          timeout=60)
        manifest = json.loads(Path(reply["manifest"]).read_text(encoding="utf-8"))
        by_name = {a["name"]: d / a["file"] for a in manifest["attachments"]}
        if "upscale_out" not in by_name:
            raise CheckError(f"{self.tag}: /readback 缺 upscale_out")
        path = by_name["upscale_out"]
        raw = path.read_bytes()
        meta, payload = base.parse_raw(path)
        vals = base.decode_f16(payload) if meta["format"] == "rgba16_sfloat" else \
            base.decode_f32(payload)
        return {"sha256": sha256_bytes(raw), "path": str(path), "meta": meta, "vals": vals,
                "frame": manifest.get("frame")}

    def shot(self, name: str) -> dict:
        rel = f"screenshots/{name}.png"
        reply = smoke.rpc(self.port, "/shot", {"file": rel}, timeout=60)
        path = Path(reply["file"])
        if not path.is_file():
            raise CheckError(f"{self.tag}: /shot 回包 {path} 不存在")
        data = path.read_bytes()
        dest = self.out_dir / f"{name}.png"
        dest.write_bytes(data)
        path.unlink(missing_ok=True)
        return {"md5": hashlib.md5(data).hexdigest(), "sha256": sha256_bytes(data),
                "bytes": len(data), "path": str(dest)}


def run_engine_case(tag: str, tunables: dict | None) -> dict:
    port = smoke.pick_rpc_port()
    stage_engine_config(port, tunables)
    runtime_before = sha256_file(STAGING / "runtime.lua")
    log_path = LOGS / f"engine_{tag}.log"
    with EngineSession(tag, port, log_path, OUT / f"engine_{tag}") as s:
        state = s.state()
        rb = s.readback_upscale_out("base")
        shot = s.shot(f"candidate_check_{tag}")
    runtime_after = sha256_file(STAGING / "runtime.lua")
    return {"state": state, "readback": rb, "shot": shot,
            "runtime_before": runtime_before, "runtime_after": runtime_after,
            "log": str(log_path)}


def run_engine_reject_out_of_domain(tag: str) -> dict:
    """staging 写域外 sharpness=1.5 → 引擎必须启动 fail-fast（不接受/不 clamp）。"""
    port = smoke.pick_rpc_port()
    stage_engine_config(port, None)
    path = STAGING / "runtime.lua"
    path.write_text(insert_tunables_text(path.read_text(encoding="utf-8"),
                                         "sharpness = 1.5"), encoding="utf-8")
    log_path = LOGS / f"engine_{tag}.log"
    rc: object
    with open(log_path, "w", encoding="utf-8") as lf:
        proc = subprocess.Popen([str(EXE)], cwd=BUILD_KDX, env=smoke.engine_env(False),
                                stdout=lf, stderr=subprocess.STDOUT)
        try:
            rc = proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            rc = "TIMEOUT"
    text = log_path.read_text(encoding="utf-8", errors="replace")
    return {"rc": rc, "log": str(log_path),
            "mentions_sharpness": "fsr.tunables.sharpness" in text,
            "mentions_reject": "ConfigLoadFailed" in text}


def max_abs_diff_vals(a: list[float], b: list[float]) -> float:
    if len(a) != len(b):
        raise CheckError(f"回读长度不符 {len(a)} vs {len(b)}")
    m = 0.0
    for x, y in zip(a, b):
        if math.isfinite(x) and math.isfinite(y):
            m = max(m, abs(x - y))
    return m


# ══════════════════════════════════════════════════════════════ 真 GPU 主体
def real_run() -> int:
    if not TOOL.is_file():
        fail(f"缺执行器 {TOOL}（先 cmake --build build --target fsr_own_oracle）")
    if not IMGQA.is_file():
        fail(f"缺 imgqa {IMGQA}")
    if not EXE.is_file():
        fail(f"缺引擎二进制 {EXE}")
    smoke.STAGING = STAGING
    smoke.single_instance_or_die()
    for d in (OUT, RUNS, LOGS, DATASETS):
        d.mkdir(parents=True, exist_ok=True)
    seed_info = compile_seed_shader()
    runtime_before = RUNTIME_LUA.read_bytes()
    runtime_sha = sha256_bytes(runtime_before)
    evidence_logs: list[str] = []

    # 1) 自包含数据集：train/val 两序列（模板 GT）→ 基线前向 dump → GT 缩放 → split
    train_tpl = DATASETS / "train_tpl"
    val_tpl = DATASETS / "val_tpl"
    write_seq_dataset(train_tpl, [tb.gen_frame(t, WIDTH, HEIGHT) for t in range(TRAIN_FRAMES)],
                      "train_seq")
    write_seq_dataset(val_tpl, [tb.gen_frame(t + 20, WIDTH, HEIGHT) for t in range(VAL_FRAMES)],
                      "val_seq")
    ft = OUT / "forward_dump_train"
    fv = OUT / "forward_dump_val"
    dump_t = run_tbptt("base_dump_train", train_tpl, window=TRAIN_FRAMES, lam=0.0,
                       sharpness=0.2, dump_dir=ft)
    dump_v = run_tbptt("base_dump_val", val_tpl, window=VAL_FRAMES, lam=0.0,
                       sharpness=0.2, dump_dir=fv)
    evidence_logs += [dump_t["_log"], dump_v["_log"]]

    data_root = DATASETS / "root"
    if data_root.exists():
        shutil.rmtree(data_root)
    data_root.mkdir(parents=True)
    scale_gt_dataset(train_tpl, data_root / "train_seq", ft, ALPHA, TRAIN_FRAMES)
    scale_gt_dataset(val_tpl, data_root / "val_seq", fv, ALPHA, VAL_FRAMES)
    split_path = OUT / "split.json"
    split_path.write_text(json.dumps({
        "schema": "gt-split-v1", "train": ["train_seq"], "validation": ["val_seq"]}),
        encoding="utf-8")
    val_seq_dir = data_root / "val_seq"
    # seq-metrics manifest 前置自检（字段模型）
    man_errs = validate_seq_manifest_model(
        json.loads((val_seq_dir / "manifest.json").read_text(encoding="utf-8")))
    if man_errs:
        fail("validation manifest 不合 seq-metrics 模型: " + "; ".join(man_errs))

    readings: dict = {
        "schema": "training-candidate-fixture-v1",
        "host": socket.gethostname(),
        "seed_shader": seed_info,
        "dataset": {
            "width": WIDTH, "height": HEIGHT, "alpha": ALPHA, "lambda": LAMBDA,
            "train_frames": TRAIN_FRAMES, "val_frames": VAL_FRAMES,
            "window": K_MAIN, "burnin": B_MAIN, "stride": STRIDE_MAIN,
            "optimizer": "sgd", "lr": SGD_LR, "steps": SGD_STEPS,
            "note": "GT = out_base + alpha*(gt_base-out_base)；train/val 相位不同；"
                    "每窗口独立片段（段首 reset）",
        },
        "checks": {},
        "evidence_logs": evidence_logs,
    }

    # 2) 训练主档（SGD lr=1.0 16 步）+ 确定性重跑
    base_run, base_info = run_train("train_main", data_root=data_root, split=split_path,
                                    optimizer="sgd", lr=SGD_LR, steps=SGD_STEPS)
    evidence_logs.append(base_info["log"])
    if not base_run["formal"]:
        fail("训练主档 formal 应为 true（loss=l2_temporal, λ>0）")
    if base_run["step_count"] != SGD_STEPS:
        fail(f"步数不符: {base_run['step_count']} ≠ {SGD_STEPS}")
    tr_ev = base_run["train_evals"]
    if len(tr_ev) < 2:
        fail("缺 train_evals initial/final")
    drop_errs = ts.check_loss_decreased(tr_ev[0]["mean_window_loss"],
                                        tr_ev[-1]["mean_window_loss"])
    if drop_errs:
        fail("train loss: " + "; ".join(drop_errs))
    val_errs = ts.check_loss_decreased(base_run["validation"][0]["mean_window_loss"],
                                       base_run["validation"][-1]["mean_window_loss"])
    if val_errs:
        fail("validation loss: " + "; ".join(val_errs))
    for st in base_run["steps"]:
        if not (math.isfinite(st["grad_norm_pre"]) and st["grad_norm_pre"] > 0):
            fail(f"梯度范数异常: {st['grad_norm_pre']!r}")
        for g in st["semantic_grads"]:
            if not math.isfinite(float(g)):
                fail("语义梯度非有限")
    cand_path = Path(base_info["candidate"])
    cand_doc = ok.parse_candidate_text(cand_path.read_text(encoding="utf-8"))
    cand_by_key = {k: ok.f32(float(cand_doc["by_key"][k])) for k in PARAM_KEYS}
    dom_errs = validate_candidate_params(cand_by_key)
    if dom_errs:
        fail("候选表域校验: " + "; ".join(dom_errs))
    cand_match_errs = ts.check_candidate_matches(base_run, cand_path)
    if cand_match_errs:
        fail("候选表对拍: " + "; ".join(cand_match_errs))
    opt_errs = ts.check_optimizer_steps(base_run)
    if opt_errs:
        fail("优化器参考对拍: " + "; ".join(opt_errs))
    ck_path = Path(base_info["checkpoint"])
    ck_parsed = ts.parse_checkpoint_file(ck_path)
    ck_errs = ts.check_checkpoint_matches(base_run, ck_parsed)
    if ck_errs:
        fail("checkpoint 对拍: " + "; ".join(ck_errs))
    init_p = base_run["initial_params"]
    fin_p = base_run["final_params"]
    deltas = {k: float(fin_p[k]) - float(init_p[k]) for k in SEMANTIC_KEYS}
    if abs(deltas["sharpness"]) <= 1e-4:
        fail(f"sharpness 更新过小: {deltas['sharpness']!r}")
    zero_grad_params = {}
    for i, k in enumerate(SEMANTIC_KEYS):
        if all(float(s["semantic_grads"][i]) == 0.0 for s in base_run["steps"]):
            zero_grad_params[k] = True
            if ok.bits_of_f32(ok.f32(float(fin_p[k]))) != ok.bits_of_f32(
                    ok.f32(float(init_p[k]))):
                fail(f"零梯度参数被改动: {k}")
    readings["checks"]["train_main"] = {
        "initial_params": init_p, "final_params": fin_p, "param_deltas": deltas,
        "zero_grad_params": zero_grad_params,
        "train_eval_initial": tr_ev[0]["mean_window_loss"],
        "train_eval_final": tr_ev[-1]["mean_window_loss"],
        "train_drop": tr_ev[0]["mean_window_loss"] - tr_ev[-1]["mean_window_loss"],
        "validation_initial": base_run["validation"][0]["mean_window_loss"],
        "validation_final": base_run["validation"][-1]["mean_window_loss"],
        "validation_drop": (base_run["validation"][0]["mean_window_loss"]
                            - base_run["validation"][-1]["mean_window_loss"]),
        "step_losses": [s["window_loss"] for s in base_run["steps"]],
        "grad_norms_pre": [s["grad_norm_pre"] for s in base_run["steps"]],
        "grad_norms_post": [s["grad_norm_post"] for s in base_run["steps"]],
        "semantic_grads": [s["semantic_grads"] for s in base_run["steps"]],
        "candidate_path": str(cand_path), "candidate_sha256": sha256_file(cand_path),
        "checkpoint_path": str(ck_path), "checkpoint_sha256": sha256_file(ck_path),
        "candidate_by_key": cand_by_key,
        "run_sha": base_run["run_sha"], "formal": base_run["formal"],
        "timing": base_run.get("timing"),
        "memory_total_bytes": base_run.get("memory", {}).get("totalAllocatedBytes"),
        "log": base_info["log"],
    }

    det_run, det_info = run_train("train_det2", data_root=data_root, split=split_path,
                                  optimizer="sgd", lr=SGD_LR, steps=SGD_STEPS)
    evidence_logs.append(det_info["log"])
    if det_run["run_sha"] != base_run["run_sha"]:
        fail(f"两跑 run_sha 不一致: {det_run['run_sha']} vs {base_run['run_sha']}")
    if Path(det_info["candidate"]).read_bytes() != cand_path.read_bytes():
        fail("两跑候选文件字节不一致")
    if Path(det_info["checkpoint"]).read_bytes() != ck_path.read_bytes():
        fail("两跑 checkpoint 字节不一致")
    if ts.check_determinism_key(det_run) != ts.check_determinism_key(base_run):
        fail("两跑确定性字段不一致")
    readings["checks"]["train_determinism"] = {
        "run_sha": base_run["run_sha"], "candidate_sha256": sha256_file(cand_path),
        "checkpoint_sha256": sha256_file(ck_path),
        "logs": [base_info["log"], det_info["log"]],
    }

    # 长训练回归：窗口边界重置训练描述符池（修 --steps >~20 池耗尽）；32 步必须跑通且
    # 前 16 步记录与 16 步单跑逐位相同（池重置不改结果）。
    long_run, long_info = run_train("train_long32", data_root=data_root, split=split_path,
                                    optimizer="sgd", lr=SGD_LR, steps=32)
    evidence_logs.append(long_info["log"])
    if long_run["step_count"] != 32 or len(long_run["steps"]) != 32:
        fail(f"长训练步数不符: {long_run['step_count']}")
    if long_run["steps"][:SGD_STEPS] != base_run["steps"]:
        fail("32 步长训练前 16 步记录与 16 步单跑不一致（池重置改变了结果）")
    readings["checks"]["long_train_pool_reset"] = {
        "steps": 32, "prefix_matches_16": True,
        "final_loss": long_run["train_evals"][-1]["mean_window_loss"],
        "validation_final": long_run["validation"][-1]["mean_window_loss"],
        "final_params": long_run["final_params"],
        "run_sha": long_run["run_sha"], "log": long_info["log"],
    }

    # 3) 离线留出 A/B：默认 vs 候选（候选来自 Lua 表）+ checkpoint 对照
    dump_default = OUT / "eval_default"
    dump_default_rep = OUT / "eval_default_rep"
    dump_cand = OUT / "eval_candidate"
    dump_cand_ckpt = OUT / "eval_candidate_ckpt"
    ev_d, ev_d_info = run_train("eval_default", data_root=data_root, split=split_path,
                                eval_only=True, eval_dump=dump_default,
                                candidate_out=RUNS / "eval_default.lua")
    ev_drep, ev_drep_info = run_train("eval_default_rep", data_root=data_root,
                                      split=split_path, eval_only=True,
                                      eval_dump=dump_default_rep,
                                      candidate_out=RUNS / "eval_default_rep.lua")
    ev_c, ev_c_info = run_train("eval_candidate", data_root=data_root, split=split_path,
                                eval_only=True, eval_dump=dump_cand,
                                init_params=cand_by_key,
                                candidate_out=RUNS / "eval_candidate.lua")
    ev_ck, ev_ck_info = run_train("eval_candidate_ckpt", data_root=data_root,
                                  split=split_path, eval_only=True, eval_dump=dump_cand_ckpt,
                                  checkpoint_in=ck_path,
                                  candidate_out=RUNS / "eval_candidate_ckpt.lua")
    evidence_logs += [ev_d_info["log"], ev_drep_info["log"], ev_c_info["log"],
                      ev_ck_info["log"]]
    default_shas = dump_frame_shas(dump_default, VAL_FRAMES)
    default_rep_shas = dump_frame_shas(dump_default_rep, VAL_FRAMES)
    cand_shas = dump_frame_shas(dump_cand, VAL_FRAMES)
    cand_ckpt_shas = dump_frame_shas(dump_cand_ckpt, VAL_FRAMES)
    if default_shas != default_rep_shas:
        fail("默认导出两跑帧 SHA 不一致")
    if cand_shas != cand_ckpt_shas:
        fail("候选 Lua 表注入(--init-param)与 checkpoint 注入导出帧不一致（候选表 ≠ checkpoint）")
    if ev_d["run_sha"] != ev_drep["run_sha"]:
        fail("默认导出两跑 run_sha 不一致")
    applied_errs = check_candidate_applied(default_shas, cand_shas)
    if applied_errs:
        fail("; ".join(applied_errs))
    # 导出默认帧必须与独立 `--tbptt --window 6 --dump-dir` 的 out_i.bin 逐字节相同
    base_forward_errs = []
    for i in range(VAL_FRAMES):
        a = sha256_file(dump_default / "val_seq" / f"frame_{i:04d}.bin")
        b = sha256_file(fv / f"out_{i}.bin")
        if a != b:
            base_forward_errs.append(f"frame {i}: eval-dump {a} ≠ tbptt out {b}")
    if base_forward_errs:
        fail("默认导出与独立前向 dump 不一致: " + "; ".join(base_forward_errs))
    if ev_c["final_params"] != ck_parsed["params"] or any(
            ok.bits_of_f32(ok.f32(float(ev_c["final_params"][k])))
            != ok.bits_of_f32(cand_by_key[k]) for k in PARAM_KEYS):
        fail("候选 eval 载入参数与候选 Lua 表不一致")
    readings["checks"]["eval_dump"] = {
        "default_frame_shas": default_shas,
        "default_rep_frame_shas": default_rep_shas,
        "candidate_frame_shas": cand_shas,
        "candidate_ckpt_frame_shas": cand_ckpt_shas,
        "candidate_equals_ckpt": cand_shas == cand_ckpt_shas,
        "matches_independent_tbptt_forward": True,
        "run_sha_default": ev_d["run_sha"], "run_sha_default_rep": ev_drep["run_sha"],
        "run_sha_candidate": ev_c["run_sha"], "run_sha_candidate_ckpt": ev_ck["run_sha"],
        "default_dir": str(dump_default), "candidate_dir": str(dump_cand),
        "logs": [ev_d_info["log"], ev_drep_info["log"], ev_c_info["log"],
                 ev_ck_info["log"]],
    }

    # 4) seq-metrics：default vs candidate + identity + 反锚
    sm_default_json = OUT / "seq_metrics_default.json"
    sm_cand_json = OUT / "seq_metrics_candidate.json"
    sm_default_rep_json = OUT / "seq_metrics_default_rep.json"
    _, doc_d, log_d = run_seq_metrics("seq_default", val_seq_dir, dump_default / "val_seq",
                                     sm_default_json)
    _, doc_c, log_c = run_seq_metrics("seq_candidate", val_seq_dir, dump_cand / "val_seq",
                                     sm_cand_json)
    # JSON 逐字节确定性：同一输入目录同参数再跑一遍（根字段含 seq/pred 路径，换目录会
    # 只因路径差而字符串不同，那测的是路径不是读数）。
    _, doc_drep, _ = run_seq_metrics("seq_default_rep", val_seq_dir,
                                    dump_default / "val_seq", sm_default_rep_json)
    evidence_logs += [log_d, log_c]
    for doc, label in ((doc_d, "default"), (doc_c, "candidate"), (doc_drep, "default_rep")):
        errs = check_metrics_schema(doc)
        if errs:
            fail(f"seq-metrics {label} schema: " + "; ".join(errs))
    if sm_default_json.read_bytes() != sm_default_rep_json.read_bytes():
        fail("seq-metrics 两跑 JSON 非逐字节一致")
    m_default = summary_window(doc_d)
    m_cand = summary_window(doc_c)
    m_default_all = summary_all(doc_d)
    improve_errs, notes = check_not_degraded(m_default, m_cand)
    if improve_errs:
        fail("候选相对默认退步: " + "; ".join(improve_errs))

    # identity：self 模式 + pred 拷贝（GT 原样按 frame_%04d.bin 拷贝）
    _, doc_id_self, log_id_self = run_seq_metrics(
        "seq_identity_self", val_seq_dir, None, OUT / "seq_metrics_identity_self.json")
    pred_identity = OUT / "pred_identity"
    if pred_identity.exists():
        shutil.rmtree(pred_identity)
    pred_identity.mkdir(parents=True)
    for i in range(VAL_FRAMES):
        shutil.copyfile(val_seq_dir / f"frames/{i:04d}/gt/gt_scene_hdr.bin",
                        pred_identity / f"frame_{i:04d}.bin")
    _, doc_id_pred, log_id_pred = run_seq_metrics(
        "seq_identity_pred", val_seq_dir, pred_identity, OUT / "seq_metrics_identity_pred.json")
    evidence_logs += [log_id_self, log_id_pred]
    for doc, label in ((doc_id_self, "identity_self"), (doc_id_pred, "identity_pred")):
        errs = check_identity_zero(summary_all(doc))
        if errs:
            fail(f"{label} 阳性锚: " + "; ".join(errs))
    m_id_self, m_id_pred = summary_all(doc_id_self), summary_all(doc_id_pred)
    bad = [f"{k}={m_id_self[k]!r}/{m_id_pred[k]!r}" for k in METRIC_KEYS
           if abs(m_id_self[k] - m_id_pred[k]) > 1e-15]
    if bad:
        fail("identity self 与 pred 拷贝读数不一致: " + ", ".join(bad))
    geom_errs = check_disocc_geometry_invariant(m_default, m_cand, summary_all(doc_id_self))
    if geom_errs:
        fail("几何不变量: " + "; ".join(geom_errs))

    # 反锚：冻结历史 / 错帧 / 全零 pred
    pred_frozen = OUT / "pred_frozen"
    pred_swapped = OUT / "pred_swapped"
    pred_zero = OUT / "pred_zero"
    for d in (pred_frozen, pred_swapped, pred_zero):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)
    frame0 = (dump_default / "val_seq" / "frame_0000.bin").read_bytes()
    for i in range(VAL_FRAMES):
        (pred_frozen / f"frame_{i:04d}.bin").write_bytes(frame0)
        src_idx = {2: 3, 3: 2}.get(i, i)
        shutil.copyfile(dump_default / "val_seq" / f"frame_{src_idx:04d}.bin",
                        pred_swapped / f"frame_{i:04d}.bin")
        (pred_zero / f"frame_{i:04d}.bin").write_bytes(frame0[:64] + b"\x00" * (len(frame0) - 64))
    _, doc_frozen, log_frozen = run_seq_metrics(
        "seq_frozen", val_seq_dir, pred_frozen, OUT / "seq_metrics_frozen.json")
    _, doc_swapped, log_swapped = run_seq_metrics(
        "seq_swapped", val_seq_dir, pred_swapped, OUT / "seq_metrics_swapped.json")
    _, doc_zero, log_zero = run_seq_metrics(
        "seq_zero", val_seq_dir, pred_zero, OUT / "seq_metrics_zero.json")
    evidence_logs += [log_frozen, log_swapped, log_zero]
    m_frozen = summary_all(doc_frozen)
    m_swapped = summary_all(doc_swapped)
    m_zero = summary_all(doc_zero)
    fz_errs = check_frozen_ghosting_caught(m_frozen)
    if fz_errs:
        fail("冻结历史反锚未红: " + "; ".join(fz_errs))
    sw_errs = check_swapped_frames_caught(m_default_all, m_swapped)
    if sw_errs:
        fail("错帧反锚未红: " + "; ".join(sw_errs))
    z_errs = check_zero_pred_rejected(m_default_all, m_zero)
    if z_errs:
        fail("全零 pred 反锚未红: " + "; ".join(z_errs))

    # 仪器 fail-fast：空目录 / 缺帧 / 尺寸不符 → rc=3 并要求日志点名
    pred_empty = OUT / "pred_empty"
    pred_missing = OUT / "pred_missing"
    pred_wrongsize = OUT / "pred_wrongsize"
    for d in (pred_empty, pred_missing, pred_wrongsize):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)
    for i in range(VAL_FRAMES - 1):
        shutil.copyfile(dump_default / "val_seq" / f"frame_{i:04d}.bin",
                        pred_missing / f"frame_{i:04d}.bin")
    raw_bad = base.pack_raw(WIDTH // 2, HEIGHT // 2, "rgba16_sfloat",
                            b"\x00" * ((WIDTH // 2) * (HEIGHT // 2) * 8))
    for i in range(VAL_FRAMES):
        (pred_wrongsize / f"frame_{i:04d}.bin").write_bytes(raw_bad)
    failfast = {}
    for tag, pdir, want in (("empty", pred_empty, "缺帧 idx=0"),
                            ("missing", pred_missing, "缺帧 idx=5"),
                            ("wrongsize", pred_wrongsize, "尺寸")):
        rc, _, log = run_seq_metrics(f"seq_failfast_{tag}", val_seq_dir, pdir,
                                     OUT / f"seq_metrics_failfast_{tag}.json", expect_rc=3)
        text = Path(log).read_text(encoding="utf-8")
        if want not in text:
            fail(f"seq-metrics fail-fast {tag} 日志未点名 {want!r}（见 {log}）")
        failfast[tag] = {"rc": rc, "log": log, "needle": want}
        evidence_logs.append(log)

    readings["checks"]["seq_metrics"] = {
        "default": m_default, "candidate": m_cand,
        "improvement_notes": notes,
        "improvement_errors": improve_errs,
        "identity_self": summary_all(doc_id_self),
        "identity_pred": summary_all(doc_id_pred),
        "frozen": m_frozen, "frozen_caught": True,
        "swapped": m_swapped, "swapped_caught": True,
        "zero_pred": m_zero, "zero_pred_rejected": True,
        "failfast": failfast,
        "json": {"default": str(sm_default_json), "candidate": str(sm_cand_json),
                 "identity_self": str(OUT / "seq_metrics_identity_self.json"),
                 "identity_pred": str(OUT / "seq_metrics_identity_pred.json"),
                 "frozen": str(OUT / "seq_metrics_frozen.json"),
                 "swapped": str(OUT / "seq_metrics_swapped.json"),
                 "zero": str(OUT / "seq_metrics_zero.json")},
        "json_deterministic": True,
        "logs": [log_d, log_c, log_id_self, log_id_pred, log_frozen, log_swapped,
                 log_zero],
    }

    # 5) 候选回灌引擎（staging 配置副本；仓库 configs/runtime.lua 绝不触碰）
    eng_d = run_engine_case("default", None)
    eng_d2 = run_engine_case("default2", None)
    eng_c = run_engine_case("candidate", cand_by_key)
    eng_c2 = run_engine_case("candidate2", cand_by_key)
    evidence_logs += [eng_d["log"], eng_d2["log"], eng_c["log"], eng_c2["log"]]
    for case, expected, label in ((eng_d, DEFAULT_BY_KEY, "default"),
                                  (eng_d2, DEFAULT_BY_KEY, "default2")):
        errs = check_state_tunables(case["state"], expected)
        if errs:
            fail(f"engine {label} /state: " + "; ".join(errs))
    for case, label in ((eng_c, "candidate"), (eng_c2, "candidate2")):
        errs = check_state_tunables(case["state"], cand_by_key)
        if errs:
            fail(f"engine {label} /state: " + "; ".join(errs))
    if eng_d["readback"]["sha256"] != eng_d2["readback"]["sha256"]:
        fail("引擎默认两独立进程 upscale_out 不一致（基准不确定）")
    if eng_c["readback"]["sha256"] != eng_c2["readback"]["sha256"]:
        fail("引擎候选两独立进程 upscale_out 不一致（基准不确定）")
    if eng_d["shot"]["sha256"] != eng_d2["shot"]["sha256"]:
        fail("引擎默认两独立进程截图不一致")
    if eng_c["shot"]["sha256"] != eng_c2["shot"]["sha256"]:
        fail("引擎候选两独立进程截图不一致")
    if eng_d["readback"]["sha256"] == eng_c["readback"]["sha256"]:
        fail("引擎候选 upscale_out 与默认逐位相同（候选未被消费/无效参数）")
    if eng_d["shot"]["sha256"] == eng_c["shot"]["sha256"]:
        fail("引擎候选截图与默认逐位相同（候选未被消费）")
    rb_max_diff = max_abs_diff_vals(eng_d["readback"]["vals"], eng_c["readback"]["vals"])
    if not (rb_max_diff > 0.0):
        fail("引擎候选 upscale_out 像素无差异")
    for case, label in ((eng_d, "default"), (eng_c, "candidate")):
        if case["runtime_before"] != case["runtime_after"]:
            fail(f"engine {label} 改写了 staging runtime.lua")
    ood = run_engine_reject_out_of_domain("reject_out_of_domain")
    if ood["rc"] in (0, "TIMEOUT"):
        fail(f"域外参数引擎未拒启动: rc={ood['rc']!r}（见 {ood['log']}）")
    if not (ood["mentions_sharpness"] and ood["mentions_reject"]):
        fail(f"域外参数拒绝日志未点名 fsr.tunables.sharpness/ConfigLoadFailed（见 {ood['log']}）")
    evidence_logs.append(ood["log"])

    # 6) 工具层越权/域外红线（rc=2）
    rej_cand_rt, rej_cand_rt_info = run_train(
        "reject_candidate_runtime", data_root=data_root, split=split_path, steps=1,
        extra=["--candidate-out", str(RUNTIME_LUA)], expect_rc=2)
    rej_dump_rt, rej_dump_rt_info = run_train(
        "reject_eval_dump_runtime", data_root=data_root, split=split_path, steps=1,
        extra=["--eval-dump", str(RUNTIME_LUA)], expect_rc=2)
    rej_dom, rej_dom_info = run_train(
        "reject_init_domain", data_root=data_root, split=split_path, steps=1,
        extra=["--init-param", "sharpness=1.5"], expect_rc=2)
    rej_nan, rej_nan_info = run_train(
        "reject_init_nan", data_root=data_root, split=split_path, steps=1,
        extra=["--init-param", "sharpness=nan"], expect_rc=2)
    for tag, info, frag in (
            ("candidate_runtime", rej_cand_rt_info, "runtime.lua"),
            ("eval_dump_runtime", rej_dump_rt_info, "runtime.lua"),
            ("init_domain", rej_dom_info, "注册表域"),
            ("init_nan", rej_nan_info, "非有限")):
        text = Path(info["log"]).read_text(encoding="utf-8")
        if frag not in text:
            fail(f"红线 {tag} 日志缺片段 {frag!r}（见 {info['log']}）")
        evidence_logs.append(info["log"])
    _ = (rej_cand_rt, rej_dump_rt, rej_dom, rej_nan)

    if RUNTIME_LUA.read_bytes() != runtime_before:
        fail("运行后仓库 configs/runtime.lua 被改动（禁止改交付默认）")
    readings["checks"]["engine_reinjection"] = {
        "default_state_tunables": eng_d["state"].get("fsr", {}).get("tunables"),
        "candidate_state_tunables": eng_c["state"].get("fsr", {}).get("tunables"),
        "candidate_expected": cand_by_key,
        "default_readback_sha256": eng_d["readback"]["sha256"],
        "default2_readback_sha256": eng_d2["readback"]["sha256"],
        "candidate_readback_sha256": eng_c["readback"]["sha256"],
        "candidate2_readback_sha256": eng_c2["readback"]["sha256"],
        "readback_max_abs_diff": rb_max_diff,
        "default_shot_md5": eng_d["shot"]["md5"],
        "candidate_shot_md5": eng_c["shot"]["md5"],
        "default_shot_sha256": eng_d["shot"]["sha256"],
        "candidate_shot_sha256": eng_c["shot"]["sha256"],
        "default_shot_png": eng_d["shot"]["path"],
        "candidate_shot_png": eng_c["shot"]["path"],
        "default_runtime_staging_unchanged": eng_d["runtime_before"] == eng_d["runtime_after"],
        "candidate_runtime_staging_unchanged": eng_c["runtime_before"] == eng_c["runtime_after"],
        "out_of_domain_engine": ood,
        "logs": [eng_d["log"], eng_d2["log"], eng_c["log"], eng_c2["log"], ood["log"]],
    }
    readings["checks"]["redlines"] = {
        "candidate_runtime_lua_rejected": True,
        "eval_dump_runtime_lua_rejected": True,
        "init_param_domain_rejected": True,
        "init_param_nonfinite_rejected": True,
        "runtime_lua_unchanged": True,
        "runtime_lua_sha256": runtime_sha,
        "logs": [rej_cand_rt_info["log"], rej_dump_rt_info["log"],
                 rej_dom_info["log"], rej_nan_info["log"]],
    }
    shutil.rmtree(STAGING, ignore_errors=True)
    readings["summary"] = {
        "train_drop": readings["checks"]["train_main"]["train_drop"],
        "validation_drop": readings["checks"]["train_main"]["validation_drop"],
        "candidate_params": fin_p,
        "candidate_sharpness_delta": deltas["sharpness"],
        "seq_metrics_default": m_default,
        "seq_metrics_candidate": m_cand,
        "engine_readback_max_abs_diff": rb_max_diff,
        "candidate_sha256": sha256_file(cand_path),
        "run_sha": base_run["run_sha"],
        "runtime_lua_sha256": runtime_sha,
    }
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2, ensure_ascii=False),
                                       encoding="utf-8")
    print(f"[training_candidate_check] train loss {tr_ev[0]['mean_window_loss']:.9g} -> "
          f"{tr_ev[-1]['mean_window_loss']:.9g} (drop "
          f"{readings['checks']['train_main']['train_drop']:.3g}); "
          f"val {base_run['validation'][0]['mean_window_loss']:.9g} -> "
          f"{base_run['validation'][-1]['mean_window_loss']:.9g}")
    print(f"[training_candidate_check] seq default mae={m_default['mae']:.9g} "
          f"warpL1={m_default['warpL1']:.9g} frozen={m_default['frozenGhostShare']:.3g}; "
          f"candidate mae={m_cand['mae']:.9g} warpL1={m_cand['warpL1']:.9g} "
          f"frozen={m_cand['frozenGhostShare']:.3g}")
    print(f"[training_candidate_check] engine /state tunables OK; readback sha "
          f"default={eng_d['readback']['sha256'][:16]} "
          f"candidate={eng_c['readback']['sha256'][:16]} max_abs_diff={rb_max_diff:.6g}; "
          f"shot md5 default={eng_d['shot']['md5'][:12]} "
          f"candidate={eng_c['shot']['md5'][:12]}")
    print(f"[training_candidate_check] PASS（readings={OUT / 'readings.json'}）")
    return 0


# ══════════════════════════════════════════════════════════════ CPU selftest
def selftest() -> int:
    tests = 0

    def expect(cond: bool, msg: str) -> None:
        if not cond:
            raise CheckError(msg)

    # 1. 候选表解析/域校验（正锚 + 缺键/未知/重复/NaN/Inf/越界反锚）
    base_vals = list(ok.DEFAULT_VALUES)
    good_text = ok.format_candidate_text("sgd", 1.0, 16, [
        base_vals[0], base_vals[1], base_vals[2], base_vals[3], base_vals[4], ok.f32(0.2043)])
    good = ok.parse_candidate_text(good_text)
    expect(validate_candidate_params(good["by_key"]) == [], "合法候选被拒")
    tests += 1
    missing_key_text = ("return {\n"
                        + "\n".join(f"    {k} = 1," for k in PARAM_KEYS[:-1]) + "\n}\n")
    sharp_tok = f"sharpness = {ok.f32(0.2043)!r}"
    vel_tok = f"velocity_factor = {base_vals[0]!r}"
    for bad_text, label in (
            (missing_key_text, "缺键"),
            (good_text.replace(vel_tok, vel_tok + ",\n    bogus_key = 1.0"), "未知键"),
            (good_text.replace(sharp_tok, f"sharpness = 0.2,\n    {sharp_tok}"), "重复键"),
            (good_text.replace(sharp_tok, "sharpness = nan"), "nan 值"),
            (good_text.replace("return {", "return {{"), "语法破坏")):
        try:
            parsed_bad = ok.parse_candidate_text(bad_text)
        except Exception:  # noqa: BLE001
            tests += 1
            continue
        expect(validate_candidate_params(parsed_bad["by_key"]) != [],
               f"坏候选未拒（{label}）: {bad_text[:60]!r}")
        tests += 1
    for bad_pair, label in (({"sharpness": 1.5}, "sharpness>1"),
                            ({"velocity_factor": -0.1}, "velocity<0"),
                            ({"accumulation_added_per_frame": 1.2}, "accum>1"),
                            ({"min_disocclusion_accumulation": 2.0}, "minDisocc>1"),
                            ({"reactiveness_scale": float("nan")}, "react nan"),
                            ({"shading_change_scale": float("inf")}, "shading inf")):
        by = dict(DEFAULT_BY_KEY)
        by.update(bad_pair)
        expect(validate_candidate_params(by) != [], f"域外候选未拒: {label}")
        tests += 1
    expect(validate_candidate_params({k: DEFAULT_BY_KEY[k] for k in PARAM_KEYS[:-1]}) != [],
           "缺键未拒")
    tests += 1

    # 2. 指标提取 + identity 阳性锚正反
    good_summary = {
        "spatial": {"mae": 0.0, "l2": 0.0, "maxAbs": 0.0},
        "temporal": {"warpL1": 0.0, "flickerExcessL1": 0.0, "frozenGhostShare": 0.0,
                     "updateRatio": 1.0, "disoccShare": 0.01, "disoccMae": 0.0},
    }
    m_id = extract_metrics(good_summary)
    expect(check_identity_zero(m_id) == [], "identity 阳性锚被误判红")
    expect(check_identity_zero({**m_id, "mae": 1e-9}) != [], "identity 非零 mae 未判红")
    expect(check_identity_zero({**m_id, "updateRatio": 1.1}) != [], "identity update != 1 未判红")
    expect(extract_metrics({"spatial": {"mae": 0.0, "l2": 0.0, "maxAbs": 0.0},
                            "temporal": {"warpL1": 0.0, "flickerExcessL1": 0.0,
                                         "frozenGhostShare": 0.0, "updateRatio": 1.0,
                                         "disoccShare": 0.01, "disoccMae": 0.0}})
           == m_id, "extract_metrics 不确定")
    tests += 4

    # 3. seq-metrics JSON schema 正反
    doc_good = {"schema": "imgqa-seq-metrics-v1", "report_only": True,
                "domain": "linear_hdr_pre_tonemap_rgb",
                "summary": {"all": good_summary, "window": good_summary}}
    expect(check_metrics_schema(doc_good) == [], "合法 seq-metrics schema 被判红")
    expect(check_metrics_schema({**doc_good, "schema": "x"}) != [], "错 schema 未判红")
    expect(check_metrics_schema({**doc_good, "summary": {"all": good_summary}}) != [],
           "缺 summary.window 未判红")
    tests += 3

    # 4. 不退化/候选生效/ghosting/错帧/全零 分类正反
    m_def = {"mae": 0.00646, "l2": 0.00791, "maxAbs": 0.1, "warpL1": 0.00974,
             "flickerExcessL1": 0.00803, "frozenGhostShare": 3.36e-6,
             "updateRatio": 1.04814, "disoccShare": 0.0105, "disoccMae": 0.00593}
    m_cand = {**m_def, "mae": 0.00645, "l2": 0.00790, "warpL1": 0.00973,
              "flickerExcessL1": 0.00803, "frozenGhostShare": 3.06e-6,
              "updateRatio": 1.04817}
    errs, _ = check_not_degraded(m_def, m_cand)
    expect(errs == [], "正常退步判据误判红: " + "; ".join(errs))
    errs, _ = check_not_degraded(m_def, {**m_cand, "mae": 0.0065})
    expect(errs != [], "mae 退化未判红")
    errs, _ = check_not_degraded(m_def, {**m_cand, "frozenGhostShare": 0.5})
    expect(errs != [], "frozenGhostShare 退化未判红")
    expect(check_candidate_applied(["a", "b"], ["a", "b"]) != [], "候选未生效未判红")
    expect(check_candidate_applied(["a", "b"], ["a", "c"]) == [], "候选生效误判红")
    expect(check_frozen_ghosting_caught(
        {**m_def, "frozenGhostShare": 0.34, "updateRatio": 0.34}) == [],
        "冻结历史正锚被误判")
    expect(check_frozen_ghosting_caught(m_def) != [], "默认参数被误判冻结")
    expect(check_swapped_frames_caught(m_def, {**m_def, "mae": 0.05, "warpL1": 0.11}) == [],
           "错帧正锚被误判")
    expect(check_swapped_frames_caught(m_def, {**m_def, "mae": 0.00647}) != [],
           "错帧无显著变化未判红")
    zero = {**m_def, "mae": 0.4, "warpL1": 0.133, "frozenGhostShare": 1.0, "updateRatio": 0.0}
    expect(check_zero_pred_rejected(m_def, zero) == [], "全零 pred 反锚被误判")
    expect(check_zero_pred_rejected(m_def, m_cand) != [], "正常候选被误判成全零")
    m_id_geo = {**m_id, "disoccShare": m_def["disoccShare"]}
    expect(check_disocc_geometry_invariant(m_def, m_cand, m_id_geo) == [], "几何不变量误判")
    expect(check_disocc_geometry_invariant(
        m_def, {**m_cand, "disoccShare": 0.02}, m_id_geo) != [], "disoccShare 变化未判红")
    tests += 12

    # 5. /state tunables 字段映射与 f32 位比对
    state_good = {"fsr": {"tunables": {STATE_FIELDS[k]: DEFAULT_BY_KEY[k] for k in PARAM_KEYS}}}
    expect(check_state_tunables(state_good, DEFAULT_BY_KEY) == [], "/state 默认映射被误判")
    expect(check_state_tunables(state_good, {**DEFAULT_BY_KEY, "sharpness": ok.f32(0.3)}) != [],
           "/state sharpness 不符未判红")
    expect(check_state_tunables({"fsr": {}}, DEFAULT_BY_KEY) != [], "/state 缺 tunables 未判红")
    expect(set(STATE_FIELDS.values()) == {
        "sharpness", "velocityFactor", "reactivenessScale", "shadingChangeScale",
        "accumulationAddedPerFrame", "minDisocclusionAccumulation"}, "state 字段名与 schema 漂移")
    tests += 4

    # 6. staging tunables 文本插入模型
    sample = "return {\n    fsr = {\n        temporal = false,\n    },\n}\n"
    out = insert_tunables_text(sample, tunables_fields_text(DEFAULT_BY_KEY))
    expect("tunables = {" in out and "sharpness" in out
           and "min_disocclusion_accumulation" in out, "tunables 未插入")
    expect(out.count("tunables = {") == 1, "tunables 插入次数 ≠ 1")
    try:
        insert_tunables_text(out, "sharpness = 0.2")
        raise CheckError("已有 tunables 表未拒")
    except CheckError:
        pass
    try:
        tunables_fields_text({**DEFAULT_BY_KEY, "sharpness": 1.5})
        raise CheckError("域外 tunables 文本未拒")
    except CheckError:
        pass
    try:
        insert_tunables_text("return {}\n", "sharpness = 0.2")
        raise CheckError("缺 fsr 块未拒")
    except CheckError:
        pass
    tests += 5

    # 7. seq-metrics manifest 字段模型（正 + 缺 timing/错 frames 条数/idx 错序/缺 velocity）
    m_ok = seq_manifest("val_seq", VAL_FRAMES)
    expect(validate_seq_manifest_model(m_ok) == [], "合法 manifest 模型被判红")
    expect(validate_seq_manifest_model({k: v for k, v in m_ok.items() if k != "timing"}) != [],
           "缺 timing 未判红")
    bad = json.loads(json.dumps(m_ok))
    bad["frames"] = bad["frames"][:-1]
    expect(validate_seq_manifest_model(bad) != [], "frames 条数不符未判红")
    bad = json.loads(json.dumps(m_ok))
    bad["frames"][2]["idx"] = 5
    expect(validate_seq_manifest_model(bad) != [], "idx 错序未判红")
    bad = json.loads(json.dumps(m_ok))
    del bad["frames"][0]["inputs"]["velocity"]
    expect(validate_seq_manifest_model(bad) != [], "缺 velocity 未判红")
    tests += 5

    print(f"[training_candidate_check] --selftest PASS（{tests} 组正反锚）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true", help="纯 CPU 自检，毫秒级")
    args = ap.parse_args()
    try:
        return selftest() if args.selftest else real_run()
    except CheckError as exc:
        print(f"\033[1;31m[training_candidate_check] FAIL:\033[0m {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
