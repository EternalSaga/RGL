#!/usr/bin/env python3
"""training_sequence_check —— 阶段 4 切片 4 dev-only **离线序列训练循环 + 首次自动调参闭环**
真 GPU 夹具（stdlib-only）。

判据本体（窗口 TBPTT 前向/loss/反向链/状态缓存、优化器纯逻辑、候选文本）在引擎/执行器内；
本脚本只做：
  1. 用系统 slangc + 仓内 `shader_recipes.tsv #COMMON` 编 dev 辅助 seed_add SPV；
  2. 自包含合成两个 `gt-dynamic-seq-v1` 序列（train/validation 各一，320×180，移动 +
     逐帧变化使时域项/梯度非零）：先用 `--tbptt` 跑连续前向 dump 输出，再按
     `GT = out + α·(gt_base − out)`（α=0.05）生成 GT；写外置 `gt-split-v1` 列表；
  3. 真 GPU 跑训练闭环（SGD 主档 + Adam + K=1 对照 + K=4 可选）：
     · 阳性：train 全量 loss 从初值下降、参数确实更新（sharpness 主变化；其余按现场
       梯度如实记录）、候选 Lua 表与内部 final_params 逐位对拍、优化器每步与独立 Python
       参考（kdxbase `upscale_optimizer` 同式）逐位对拍、checkpoint/候选/结果一致；
     · 留出隔离：验证只读 validation 序列、固定窗口/顺序；初始验证首窗 loss 与独立
       `--tbptt` 在该验证序列上的 loss 逐位一致；改 validation 数据不改任何训练步/
       参数/候选/checkpoint（只改验证读数）；
     · 确定性：两独立进程 `run_sha` / 候选文件 / checkpoint 逐字节一致；
     · 续跑：`steps=2` checkpoint → 续 `steps=4` 与单跑 `steps=4` final 参数/候选/
       checkpoint/后续步记录/最终验证读数一致；
     · 反锚（真跑）：`--loss l2` / `temporalWeight=0` 正式训练必须拒（显式 diagnostic
       放行但 `formal=false`）；split 重叠/未知序列/数据根未登记序列/窗口越界拒；
       `--ablate no-dgrad`（K=1 冒充 K=2）相对正常 K=2 梯度/步进必红（>2%）；
       `--candidate-out runtime.lua` 拒且仓库 `configs/runtime.lua` 未被改动；
       候选缺失/不匹配/验证读数造假在 selftest 模型中必被检具判红；
  4. 读数/日志落 `build/training_fixture_sequence/readings.json` + `logs/*.log`。

`--selftest`（纯 CPU，毫秒级）：训练配置红线模型、候选/checkpoint 解析与对拍分类、
优化器步进对拍模型、loss 下降/无 dgrad 差异分类、split 隔离/验证读数造假反锚分类。

退出码：0 = 全部通过；1 = 任一断言/采集/数值/反锚失败。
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
OUT = ROOT / "build" / "training_fixture_sequence"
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
import slang_locator  # noqa: E402

WIDTH, HEIGHT = 320, 180
TRAIN_FRAMES, VAL_FRAMES = 8, 6
K_MAIN, B_MAIN, STRIDE_MAIN = 2, 0, 2
ALPHA = 0.05
LAMBDA = 0.05
SGD_LR = 1.0
SGD_STEPS = 4
ADAM_LR = 0.001
NODGRAD_REL_TOL = 0.02
SEMANTIC_KEYS = ok.SEMANTIC_KEYS  # [velocity, reactiveness, shading, added, min_disocc, sharpness]
PARAM_KEYS = ok.PARAM_KEYS


class CheckError(RuntimeError):
    pass


def fail(msg: str) -> None:
    raise CheckError(msg)


# ══════════════════════════════════════════════════════════════ 模型判定（selftest 共用）
def validate_train_config_model(cfg: dict) -> list[str]:
    """训练 CLI 红线模型（与 C++ train.cppm 同判据；selftest 验非法变异判红）。"""
    errs: list[str] = []
    loss = cfg.get("loss", "l2_temporal")
    tw = cfg.get("temporal_weight", 0.05)
    allow = cfg.get("allow_nonformal", False)
    if loss not in ("l2_temporal", "l2"):
        errs.append(f"loss 非法: {loss!r}")
    if not isinstance(tw, (int, float)) or not math.isfinite(tw) or not (0.0 <= tw <= 1e6):
        errs.append(f"temporal_weight 非法: {tw!r}")
    if loss == "l2":
        if not allow:
            errs.append("正式训练禁止 loss=l2（无时域项）")
    elif isinstance(tw, (int, float)) and tw == 0.0 and not allow:
        errs.append("正式训练禁止 temporalWeight=0（无时域项）")
    window = cfg.get("window", 2)
    burnin = cfg.get("burnin", 0)
    if not isinstance(window, int) or window < 1 or window > 16:
        errs.append(f"window 非法: {window!r}")
    if not isinstance(burnin, int) or burnin < 0 or burnin > 16:
        errs.append(f"burnin 非法: {burnin!r}")
    cand = cfg.get("candidate_out", "")
    if not cand:
        errs.append("candidate_out 必填")
    elif Path(cand).name == "runtime.lua":
        errs.append("candidate_out 不得写 runtime.lua")
    opt = cfg.get("optimizer", "sgd")
    if opt not in ("sgd", "adam"):
        errs.append(f"optimizer 非法: {opt!r}")
    lr = cfg.get("lr", 0.0)
    if not isinstance(lr, (int, float)) or not math.isfinite(lr) or not (lr > 0.0):
        errs.append(f"lr 非法: {lr!r}")
    steps = cfg.get("steps", 0)
    if not isinstance(steps, int) or steps < 0 or steps > 100000:
        errs.append(f"steps 非法: {steps!r}")
    if "ablate" in cfg and cfg["ablate"] not in (
            "none", "no-dgrad", "sign-flip", "self-frame", "next-frame",
            "leak-prewindow", "wrong-state-slot", "no-restore", "half-dloss"):
        errs.append("ablate 非法")
    return errs


def check_loss_decreased(initial: float, final: float, min_drop: float = 0.0) -> list[str]:
    errs = []
    if not (math.isfinite(initial) and math.isfinite(final)):
        return [f"loss 非有限: initial={initial!r} final={final!r}"]
    drop = initial - final
    if drop <= 0.0:
        errs.append(f"loss 未下降: initial={initial!r} final={final!r} drop={drop!r}")
    elif drop < min_drop:
        errs.append(f"loss 降幅过小: drop={drop!r} < {min_drop!r}")
    return errs


def parse_candidate_file(path: Path) -> dict:
    if not path.is_file():
        raise CheckError(f"候选文件不存在: {path}")
    return ok.parse_candidate_text(path.read_text(encoding="utf-8"))


def check_candidate_matches(result: dict, cand: Path | None, text: str | None = None) -> list[str]:
    errs = []
    if text is None:
        if cand is None or not Path(cand).is_file():
            return ["候选文件未写出/缺失"]
        text = Path(cand).read_text(encoding="utf-8")
    try:
        parsed = ok.parse_candidate_text(text)
    except Exception as exc:  # noqa: BLE001
        return [f"候选文件解析失败: {exc}"]
    final = result.get("final_params", {})
    expected = [ok.f32(float(final[k])) for k in SEMANTIC_KEYS]
    errs += ok.compare_semantic_bits(expected, parsed["semantic"], "候选/内部 final_params")
    header = parsed.get("header", "")
    m = re.search(r"optimizer = (\w+), step = (\d+), learning_rate = ([^ ]+)", header)
    if not m:
        errs.append(f"候选头缺 optimizer/step/learning_rate: {header!r}")
    else:
        if m.group(1) != result.get("optimizer"):
            errs.append(f"候选 optimizer={m.group(1)} ≠ {result.get('optimizer')}")
        if int(m.group(2)) != int(result.get("step_count", -1)):
            errs.append(f"候选 step={m.group(2)} ≠ {result.get('step_count')}")
        lr_cand = ok.f32(float(m.group(3)))
        if ok.bits_of_f32(lr_cand) != ok.bits_of_f32(ok.f32(float(result.get("learning_rate")))):
            errs.append(f"候选 learning_rate={lr_cand!r} ≠ {result.get('learning_rate')!r}")
    return errs


def parse_checkpoint_file(path: Path) -> dict:
    if not path.is_file():
        raise CheckError(f"checkpoint 不存在: {path}")
    lines = path.read_text(encoding="utf-8").splitlines()
    if not lines or lines[0] != "knodax-training-checkpoint v1":
        raise CheckError(f"checkpoint 头不符: {path}")
    out: dict = {"params": {}, "config": {}}
    for line in lines[1:]:
        if not line.strip():
            continue
        tok = line.split()
        key = tok[0]
        if key == "optimizer":
            out["optimizer"] = tok[1]
        elif key == "learning_rate":
            out["learning_rate"] = ok.f32(float(tok[1]))
        elif key == "step_count":
            out["step_count"] = int(tok[1])
        elif key == "adam_beta1_pow":
            out["beta1_pow"] = float(tok[1])
        elif key == "adam_beta2_pow":
            out["beta2_pow"] = float(tok[1])
        elif key in ("adam_m", "adam_v"):
            out[key] = [float(x) for x in tok[1:]]
        elif key == "config":
            out["config"] = {
                "loss": tok[1], "window": int(tok[2]), "burnin": int(tok[3]),
                "stride": int(tok[4]), "start_frame": int(tok[5]),
                "temporal_weight": float(tok[6]), "train_windows": int(tok[7]),
            }
        elif key == "param":
            out["params"][tok[1]] = ok.f32(float(tok[2]))
        else:
            raise CheckError(f"checkpoint 未知键: {key}")
    return out


def check_checkpoint_matches(result: dict, ck: dict) -> list[str]:
    errs = []
    if ck.get("optimizer") != result.get("optimizer"):
        errs.append("checkpoint optimizer 不符")
    if ck.get("step_count") != result.get("step_count"):
        errs.append(f"checkpoint step_count={ck.get('step_count')} ≠ {result.get('step_count')}")
    if ok.bits_of_f32(ok.f32(ck.get("learning_rate", 0.0))) != ok.bits_of_f32(
            ok.f32(float(result.get("learning_rate")))):
        errs.append("checkpoint learning_rate 不符")
    final = result.get("final_params", {})
    values = [ok.f32(float(ck["params"][k])) for k in SEMANTIC_KEYS]
    expected = [ok.f32(float(final[k])) for k in SEMANTIC_KEYS]
    errs += ok.compare_semantic_bits(expected, values, "checkpoint/内部 final_params")
    return errs


def check_optimizer_steps(result: dict) -> list[str]:
    """独立 Python 参考（同式 kdxbase upscale_optimizer）逐步对拍 params_before→after。"""
    errs = []
    kind = result.get("optimizer")
    lr = ok.f32(float(result.get("learning_rate", 0.0)))
    state = ok.new_opt_state()
    for st in result.get("steps", []):
        before = [ok.f32(float(st["params_before"][k])) for k in SEMANTIC_KEYS]
        after = [ok.f32(float(st["params_after"][k])) for k in SEMANTIC_KEYS]
        grads = [ok.f32(float(g)) for g in st["semantic_grads"]]
        if st.get("grad_clipped"):
            scale = float(st["grad_scale"])
            grads = [ok.f32(float(g) * scale) for g in grads]
        expected = ok.optimizer_step(kind, lr, before, grads, state)
        errs += ok.compare_semantic_bits(expected, after,
                                         f"step {st.get('index')} 优化器参考")
    return errs


def parse_checkpoint_text(text: str) -> dict:
    tmp = OUT / "_selftest_ck.txt"
    tmp.parent.mkdir(parents=True, exist_ok=True)
    tmp.write_text(text, encoding="utf-8")
    try:
        return parse_checkpoint_file(tmp)
    finally:
        tmp.unlink(missing_ok=True)


def check_validation_readout(result: dict, *, expected_sequences: list[str],
                             independent_window_loss: float | None = None,
                             window: int = K_MAIN) -> list[str]:
    """留出读数核对：序列/窗口元数据 + 汇总自洽 + 独立 tbptt 首窗对拍（反造假）。"""
    errs = []
    vals = result.get("validation", [])
    if not vals:
        return ["缺 validation 读数"]
    if result.get("validation_sequences") != expected_sequences:
        errs.append(f"validation_sequences={result.get('validation_sequences')} ≠ {expected_sequences}")
    for entry in vals:
        wins = entry.get("windows", [])
        if not wins:
            errs.append(f"validation step {entry.get('step')} 无窗口明细")
            continue
        for w in wins:
            if w.get("sequence") not in expected_sequences:
                errs.append(f"validation 窗口含非留出序列: {w.get('sequence')}")
        total = sum(float(w["window_loss"]) for w in wins)
        if abs(total - float(entry["total_window_loss"])) > 1e-12:
            errs.append("validation total_window_loss 与逐窗明细不自洽")
        if len(wins) != entry.get("count"):
            errs.append("validation count 与窗口数不符")
        for w in wins:
            if len(w.get("frame_losses", [])) != window:
                errs.append("validation 窗口帧数 ≠ window")
    if independent_window_loss is not None:
        init = vals[0]
        wins = init.get("windows", [])
        if not wins:
            errs.append("validation initial 无窗口")
        else:
            got = float(wins[0]["window_loss"])
            if got != independent_window_loss:
                errs.append(f"validation 首窗 {got!r} ≠ 独立 tbptt 复算 {independent_window_loss!r}")
    return errs


def check_nodgrad_diff(normal_grad: float, nodgrad_grad: float) -> tuple[bool, float]:
    denom = max(abs(normal_grad), abs(nodgrad_grad), 1e-12)
    rel = abs(normal_grad - nodgrad_grad) / denom
    return (rel > NODGRAD_REL_TOL), rel


def check_determinism_key(result: dict) -> dict:
    keys = ("formal", "loss", "temporal_weight", "effective_lambda", "optimizer",
            "learning_rate", "grad_clip", "min_grad_norm", "ablate", "window", "burnin",
            "stride", "start_frame", "epochs", "steps_target", "train_sequences",
            "validation_sequences", "train_windows", "validation_windows",
            "train_window_list", "validation_window_list", "initial_params",
            "final_params", "step_count", "stopped_reason", "steps", "epoch_summary",
            "train_evals", "validation", "run_sha")
    return {k: result.get(k) for k in keys}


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
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    (LOGS / "seed_compile.log").write_text(
        "$ " + " ".join(cmd) + "\n" + (p.stdout or "") + (p.stderr or "")
        + f"\nrc={p.returncode}\n", encoding="utf-8")
    if p.returncode != 0 or not SEED_SPV.is_file():
        fail(f"seed shader 编译失败 rc={p.returncode}（见 {LOGS/'seed_compile.log'}）")
    return {"slangc": str(slangc), "spv": str(SEED_SPV),
            "sha256": hashlib.sha256(SEED_SPV.read_bytes()).hexdigest(),
            "bytes": SEED_SPV.stat().st_size}


def write_raw_dataset(root: Path, frames) -> None:
    """写 gt-dynamic-seq-v1 原始数据集（同 training_tbptt_check 口径，自包含）。"""
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    manifest_frames = []
    for t, (color, depth, vel, gt) in enumerate(frames):
        d = root / "frames" / f"{t:04d}"
        (d / "inputs").mkdir(parents=True)
        (d / "gt").mkdir(parents=True)
        (root / f"frames/{t:04d}/inputs/color.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba16_sfloat", struct.pack(f"<{len(color)}e", *color)))
        (root / f"frames/{t:04d}/inputs/scene_hdr.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba16_sfloat", struct.pack(f"<{len(color)}e", *color)))
        (root / f"frames/{t:04d}/inputs/depth.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "d32_sfloat", struct.pack(f"<{len(depth)}f", *depth)))
        (root / f"frames/{t:04d}/inputs/velocity.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba16_sfloat", struct.pack(f"<{len(vel)}e", *vel)))
        (root / f"frames/{t:04d}/gt/gt_scene_hdr.bin").write_bytes(
            base.pack_raw(WIDTH, HEIGHT, "rgba32_sfloat", struct.pack(f"<{len(gt)}f", *gt)))
        manifest_frames.append({
            "idx": t,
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
    (root / "manifest.json").write_text(json.dumps(
        {"schema": "gt-dynamic-seq-v1", "frames": manifest_frames}, indent=2), encoding="utf-8")


def scale_gt_dataset(src: Path, dst: Path, out_dump: Path, alpha: float, n: int) -> None:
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


def run_tbptt(tag: str, dataset: Path, *, window: int, burnin: int = 0,
              sharpness: float = 0.2, lam: float = LAMBDA, dump_dir: Path | None = None) -> dict:
    out_json = RUNS / f"{tag}_tbptt.json"
    cmd = [str(TOOL), "--tbptt", "--dataset", str(dataset),
           "--window", str(window), "--burnin", str(burnin),
           "--lambda", repr(lam), "--sharpness", repr(sharpness),
           "--shader-dir", str(SHADER_DIR), "--seed-spv", str(SEED_SPV),
           "--ablate", "none", "--out", str(out_json)]
    if dump_dir is not None:
        if dump_dir.exists():
            shutil.rmtree(dump_dir)
        dump_dir.mkdir(parents=True)
        cmd += ["--dump-dir", str(dump_dir)]
    log_path = LOGS / f"{tag}_tbptt.log"
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    log_path.write_text("$ " + " ".join(cmd) + "\n" + (p.stdout or "")
                        + (p.stderr or "") + f"\nrc={p.returncode}\n", encoding="utf-8")
    if p.returncode != 0:
        fail(f"{tag}: --tbptt rc={p.returncode}（见 {log_path}）")
    if not out_json.is_file():
        fail(f"{tag}: --tbptt 未写 {out_json}")
    d = json.loads(out_json.read_text(encoding="utf-8"))
    if d.get("vvl", {}).get("errors", 1) != 0:
        fail(f"{tag}: --tbptt VVL errors={d['vvl'].get('errors')}")
    d["_log"] = str(log_path)
    return d


def run_train(tag: str, *, data_root: Path, split: Path, window: int = K_MAIN,
              burnin: int = B_MAIN, stride: int | None = None,
              optimizer: str = "sgd", lr: float = SGD_LR, steps: int = 0,
              epochs: int | None = None, extra: list[str] | None = None,
              expect_rc: int = 0, checkpoint_in: Path | None = None,
              checkpoint_out: Path | None = True, candidate_out: Path | None = True,
              out_json: Path | None = True) -> dict:
    RUNS.mkdir(parents=True, exist_ok=True)
    LOGS.mkdir(parents=True, exist_ok=True)
    if stride is None:
        stride = window
    out_path = (RUNS / f"{tag}.json") if out_json is True else Path(out_json or (RUNS / f"{tag}.json"))
    cand_path = RUNS / f"{tag}.lua" if candidate_out is True else (
        None if candidate_out is None else Path(candidate_out))
    ck_path = RUNS / f"{tag}.ckpt" if checkpoint_out is True else (
        None if checkpoint_out is None else Path(checkpoint_out))
    cmd = [str(TOOL), "--train", "--data-root", str(data_root), "--split", str(split),
           "--window", str(window), "--burnin", str(burnin), "--stride", str(stride),
           "--optimizer", optimizer, "--lr", repr(lr),
           "--shader-dir", str(SHADER_DIR), "--seed-spv", str(SEED_SPV),
           "--ablate", "none"]
    if steps > 0:
        cmd += ["--steps", str(steps)]
    elif epochs is not None:
        cmd += ["--epochs", str(epochs)]
    if cand_path is not None:
        cmd += ["--candidate-out", str(cand_path)]
    if ck_path is not None:
        cmd += ["--checkpoint-out", str(ck_path)]
    if checkpoint_in is not None:
        cmd += ["--checkpoint-in", str(checkpoint_in)]
    cmd += ["--out", str(out_path)]
    if extra:
        cmd += [str(x) for x in extra]
    log_path = LOGS / f"{tag}.log"
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    log_path.write_text("$ " + " ".join(cmd) + "\n" + (p.stdout or "")
                        + (p.stderr or "") + f"\nrc={p.returncode}\n", encoding="utf-8")
    info = {"rc": p.returncode, "log": str(log_path),
            "candidate": None if cand_path is None else str(cand_path),
            "checkpoint": None if ck_path is None else str(ck_path),
            "out_json": str(out_path)}
    if p.returncode != expect_rc:
        fail(f"{tag}: rc={p.returncode} 期望 {expect_rc}（见 {log_path}）")
    if p.returncode == 0:
        if not out_path.is_file():
            fail(f"{tag}: 未写结果 JSON {out_path}")
        d = json.loads(out_path.read_text(encoding="utf-8"))
        if d.get("vvl", {}).get("errors", 1) != 0:
            fail(f"{tag}: VVL errors={d['vvl'].get('errors')}（见 {log_path}）")
        d["_log"] = str(log_path)
        d["_info"] = info
        return d
    return info


# ══════════════════════════════════════════════════════════════ 真 GPU 主体
def real_run() -> int:
    if not TOOL.is_file():
        fail(f"缺执行器 {TOOL}（先 cmake --build build --target fsr_own_oracle）")
    for d in (OUT, RUNS, LOGS, DATASETS):
        d.mkdir(parents=True, exist_ok=True)
    seed_info = compile_seed_shader()
    runtime_before = RUNTIME_LUA.read_bytes()

    # 1) 自包含数据集：train/val 两序列 + GT 缩放 + split
    train_base = DATASETS / "train_base"
    val_base = DATASETS / "val_base"
    write_raw_dataset(train_base, [tb.gen_frame(t, WIDTH, HEIGHT) for t in range(TRAIN_FRAMES)])
    write_raw_dataset(val_base, [tb.gen_frame(t + 20, WIDTH, HEIGHT) for t in range(VAL_FRAMES)])
    train_dump = OUT / "forward_dump_train"
    val_dump = OUT / "forward_dump_val"
    dump_t = run_tbptt("base_dump_train", train_base, window=TRAIN_FRAMES, lam=0.0,
                       dump_dir=train_dump)
    dump_v = run_tbptt("base_dump_val", val_base, window=VAL_FRAMES, lam=0.0,
                       dump_dir=val_dump)

    data_root = DATASETS / "root"
    if data_root.exists():
        shutil.rmtree(data_root)
    data_root.mkdir(parents=True)
    scale_gt_dataset(train_base, data_root / "train_seq", train_dump, ALPHA, TRAIN_FRAMES)
    scale_gt_dataset(val_base, data_root / "val_seq", val_dump, ALPHA, VAL_FRAMES)
    split_path = OUT / "split.json"
    split_path.write_text(json.dumps({
        "schema": "gt-split-v1", "train": ["train_seq"], "validation": ["val_seq"]}),
        encoding="utf-8")
    # 改 validation 数据的隔离对照根（train 数据逐字节不变，只改 val GT）
    val_mod_root = DATASETS / "root_valmod"
    if val_mod_root.exists():
        shutil.rmtree(val_mod_root)
    shutil.copytree(data_root, val_mod_root)
    shutil.rmtree(val_mod_root / "val_seq")
    scale_gt_dataset(val_base, val_mod_root / "val_seq", val_dump, 0.01, VAL_FRAMES)
    # 未登记序列根
    root_extra = DATASETS / "root_extra"
    if root_extra.exists():
        shutil.rmtree(root_extra)
    shutil.copytree(data_root, root_extra)
    shutil.copytree(val_mod_root / "val_seq", root_extra / "extra_seq")
    # 坏帧根（train_seq 帧 3 GT 截断 → 加载 fail-fast）
    root_badframe = DATASETS / "root_badframe"
    if root_badframe.exists():
        shutil.rmtree(root_badframe)
    shutil.copytree(data_root, root_badframe)
    bad_gt = root_badframe / "train_seq" / "frames" / "0003" / "gt" / "gt_scene_hdr.bin"
    bad_gt.write_bytes(bad_gt.read_bytes()[:70])
    # 坏 split
    overlap_split = OUT / "split_overlap.json"
    overlap_split.write_text(json.dumps({
        "schema": "gt-split-v1", "train": ["train_seq"], "validation": ["train_seq"]}),
        encoding="utf-8")
    missing_split = OUT / "split_missing_seq.json"
    missing_split.write_text(json.dumps({
        "schema": "gt-split-v1", "train": ["train_seq"], "validation": ["ghost_seq"]}),
        encoding="utf-8")

    readings: dict = {
        "schema": "training-sequence-fixture-v1",
        "host": socket.gethostname(),
        "seed_shader": seed_info,
        "dataset": {
            "width": WIDTH, "height": HEIGHT, "alpha": ALPHA, "lambda": LAMBDA,
            "train_frames": TRAIN_FRAMES, "val_frames": VAL_FRAMES,
            "train_windows": TRAIN_FRAMES // STRIDE_MAIN,
            "val_windows": VAL_FRAMES // STRIDE_MAIN,
            "window": K_MAIN, "stride": STRIDE_MAIN,
            "note": "GT = out_base + alpha*(gt_base-out_base)；train/val 序列相位不同；"
                    "每窗口独立片段（段首 reset）",
        },
        "checks": {},
        "evidence_logs": [dump_t["_log"], dump_v["_log"]],
    }
    log_ev = readings["evidence_logs"]

    # 2) 正式 SGD 主档（K=2 B=0，4 步 = 1 epoch 全 train 窗口）
    base_run = run_train("sgd_base", data_root=data_root, split=split_path,
                         window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR,
                         steps=SGD_STEPS)
    log_ev.append(base_run["_log"])
    if not base_run["formal"]:
        fail("SGD 主档 formal 应为 true（loss=l2_temporal, λ>0）")
    if base_run["step_count"] != SGD_STEPS or len(base_run["steps"]) != SGD_STEPS:
        fail(f"SGD 主档步数不符: step_count={base_run['step_count']}")
    if base_run["train_windows"] != TRAIN_FRAMES // STRIDE_MAIN:
        fail("train_windows 计数不符")
    tr_ev = base_run["train_evals"]
    if len(tr_ev) < 2:
        fail("缺 train_evals initial/final")
    drop_errs = check_loss_decreased(tr_ev[0]["mean_window_loss"],
                                     tr_ev[-1]["mean_window_loss"])
    if drop_errs:
        fail("SGD 主档 train loss: " + "; ".join(drop_errs))
    train_drop = tr_ev[0]["mean_window_loss"] - tr_ev[-1]["mean_window_loss"]
    # 候选/优化器/checkpoint 对拍
    cand_errs = check_candidate_matches(base_run, Path(base_run["_info"]["candidate"]))
    if cand_errs:
        fail("SGD 主档候选: " + "; ".join(cand_errs))
    opt_errs = check_optimizer_steps(base_run)
    if opt_errs:
        fail("SGD 主档优化器参考不符: " + "; ".join(opt_errs))
    ck_base = parse_checkpoint_file(Path(base_run["_info"]["checkpoint"]))
    ck_errs = check_checkpoint_matches(base_run, ck_base)
    if ck_errs:
        fail("SGD 主档 checkpoint: " + "; ".join(ck_errs))
    # 参数更新：sharpness 必须有位移；其余按现场如实记录
    init_p = base_run["initial_params"]
    fin_p = base_run["final_params"]
    moved = {k: float(fin_p[k]) - float(init_p[k]) for k in SEMANTIC_KEYS}
    if abs(moved["sharpness"]) <= 1e-7:
        fail(f"sharpness 未更新: delta={moved['sharpness']}")
    # 结构性零/无梯度参数必须逐位不动；有梯度参数按现场如实记录
    zero_grad_params = {}
    for i, k in enumerate(SEMANTIC_KEYS):
        all_zero = all(float(s["semantic_grads"][i]) == 0.0 for s in base_run["steps"])
        if all_zero:
            zero_grad_params[k] = True
            if ok.bits_of_f32(ok.f32(float(fin_p[k]))) != ok.bits_of_f32(
                    ok.f32(float(init_p[k]))):
                fail(f"零梯度参数被改动: {k} {init_p[k]!r} -> {fin_p[k]!r}")
    steps_nz = [s["index"] for s in base_run["steps"]
                if abs(float(s["semantic_grads"][5])) > 0]
    if not steps_nz:
        fail("所有步 sharpness 梯度均 0")
    readings["checks"]["sgd_main"] = {
        "initial_params": init_p, "final_params": fin_p, "param_deltas": moved,
        "zero_gradient_params_unchanged": zero_grad_params,
        "train_eval_initial": tr_ev[0]["mean_window_loss"],
        "train_eval_final": tr_ev[-1]["mean_window_loss"],
        "train_drop": train_drop,
        "validation_initial": base_run["validation"][0]["mean_window_loss"],
        "validation_final": base_run["validation"][-1]["mean_window_loss"],
        "step_losses": [s["window_loss"] for s in base_run["steps"]],
        "step_grad_norms": [s["grad_norm_pre"] for s in base_run["steps"]],
        "step_semantic_grads": [s["semantic_grads"] for s in base_run["steps"]],
        "run_sha": base_run["run_sha"], "candidate_ok": True,
        "checkpoint_ok": True, "optimizer_ref_ok": True, "formal": base_run["formal"],
        "timing": base_run.get("timing"), "memory_total_bytes":
            base_run.get("memory", {}).get("totalAllocatedBytes"),
    }

    # 3) 验证留出：序列/窗口元数据 + 独立 tbptt 首窗对拍 + 与 train 首窗不同
    val_seq_dir = data_root / "val_seq"
    val_indep = run_tbptt("val_independent", val_seq_dir, window=K_MAIN, burnin=B_MAIN,
                          sharpness=0.2, lam=LAMBDA)
    log_ev.append(val_indep["_log"])
    val_readout_errs = check_validation_readout(
        base_run, expected_sequences=["val_seq"],
        independent_window_loss=float(val_indep["loss_window"]), window=K_MAIN)
    if val_readout_errs:
        fail("验证读数反锚: " + "; ".join(val_readout_errs))
    train_first_loss = float(base_run["train_evals"][0]["windows"][0]["window_loss"])
    val_first_loss = float(base_run["validation"][0]["windows"][0]["window_loss"])
    if abs(train_first_loss - val_first_loss) < 1e-12:
        fail("train/validation 首窗 loss 相同（数据集未区分/验证读数可能抄训练集）")
    # 反锚：伪造验证读数（抄训练集）必被检具判红
    fabricated = json.loads(json.dumps(base_run))
    for w in fabricated["validation"][0]["windows"]:
        w["window_loss"] = train_first_loss
    fabricated["validation"][0]["total_window_loss"] = (
        train_first_loss * fabricated["validation"][0]["count"])
    fab_errs = check_validation_readout(fabricated, expected_sequences=["val_seq"],
                                        independent_window_loss=float(val_indep["loss_window"]))
    if not fab_errs:
        fail("验证读数造假反锚未红（检具失效）")
    readings["checks"]["validation_isolation"] = {
        "independent_tbptt_window0": float(val_indep["loss_window"]),
        "reported_validation_window0": val_first_loss,
        "train_window0": train_first_loss,
        "fabricated_readout_rejected": fab_errs,
        "log": val_indep["_log"],
    }

    # 4) 验证集隔离真跑：只改 validation 数据，训练步/参数/候选/checkpoint 不变
    valmod_run = run_train("sgd_steps2_valmod", data_root=val_mod_root, split=split_path,
                           window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR,
                           steps=2)
    log_ev.append(valmod_run["_log"])
    readings["checks"]["validation_data_does_not_train"] = {
        "validation_changed": valmod_run["validation"][0]["mean_window_loss"]
            != base_run["validation"][0]["mean_window_loss"],
        "train_step0_loss_same": valmod_run["steps"][0]["window_loss"]
            == base_run["steps"][0]["window_loss"],
        "val_initial": [base_run["validation"][0]["mean_window_loss"],
                        valmod_run["validation"][0]["mean_window_loss"]],
        "log": valmod_run["_log"],
    }

    # 5) 确定性两跑（独立进程）+ 候选/checkpoint 逐字节
    det1 = run_train("det_run1", data_root=data_root, split=split_path,
                     window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR,
                     steps=SGD_STEPS)
    det2 = run_train("det_run2", data_root=data_root, split=split_path,
                     window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR,
                     steps=SGD_STEPS)
    log_ev += [det1["_log"], det2["_log"]]
    if det1["run_sha"] != det2["run_sha"]:
        fail(f"两跑 run_sha 不一致: {det1['run_sha']} vs {det2['run_sha']}")
    if check_determinism_key(det1) != check_determinism_key(det2):
        fail("两跑确定性字段不一致（loss/梯度/参数/验证读数）")
    c1 = Path(det1["_info"]["candidate"]).read_bytes()
    c2 = Path(det2["_info"]["candidate"]).read_bytes()
    if c1 != c2:
        fail("两跑候选文件字节不一致")
    k1 = Path(det1["_info"]["checkpoint"]).read_bytes()
    k2 = Path(det2["_info"]["checkpoint"]).read_bytes()
    if k1 != k2:
        fail("两跑 checkpoint 字节不一致")
    readings["checks"]["determinism"] = {
        "run_sha": det1["run_sha"], "fields_equal": True,
        "candidate_sha": hashlib.sha256(c1).hexdigest(),
        "checkpoint_sha": hashlib.sha256(k1).hexdigest(),
        "logs": [det1["_log"], det2["_log"]],
    }

    # 6) 续跑 checkpoint 等价：steps=2 -> 续 steps=4 == 单跑 steps=4
    seg1 = run_train("resume_seg1", data_root=data_root, split=split_path,
                     window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR, steps=2)
    seg2 = run_train("resume_seg2", data_root=data_root, split=split_path,
                     window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR, steps=4,
                     checkpoint_in=Path(seg1["_info"]["checkpoint"]))
    log_ev += [seg1["_log"], seg2["_log"]]
    # 与 base_run 对 final 参数（位）、候选字节、checkpoint 字节、后续步记录、最终验证
    if ok.compare_semantic_bits(
            [ok.f32(float(base_run["final_params"][k])) for k in SEMANTIC_KEYS],
            [ok.f32(float(seg2["final_params"][k])) for k in SEMANTIC_KEYS], "续跑 final"):
        fail("续跑 final_params 与单跑不符")
    if Path(seg2["_info"]["candidate"]).read_bytes() != Path(
            base_run["_info"]["candidate"]).read_bytes():
        fail("续跑候选文件与单跑字节不一致")
    if Path(seg2["_info"]["checkpoint"]).read_bytes() != Path(
            base_run["_info"]["checkpoint"]).read_bytes():
        fail("续跑 checkpoint 与单跑字节不一致")
    if len(seg2["steps"]) != 2 or seg2["steps"] != base_run["steps"][2:]:
        fail("续跑步记录与单跑第 3/4 步不一致")
    base_final_val = [v for v in base_run["validation"] if v["step"] == SGD_STEPS]
    seg2_final_val = [v for v in seg2["validation"] if v["step"] == SGD_STEPS]
    if not base_final_val or not seg2_final_val or base_final_val[-1] != seg2_final_val[-1]:
        fail("续跑最终验证读数与单跑不一致")
    readings["checks"]["resume_equivalence"] = {
        "seg1_checkpoint": seg1["_info"]["checkpoint"],
        "seg2_steps": [s["index"] for s in seg2["steps"]],
        "final_params_match": True, "candidate_bytes_match": True,
        "checkpoint_bytes_match": True, "steps_match_single_run": True,
        "final_validation_match": True,
        "logs": [seg1["_log"], seg2["_log"]],
    }
    # 顺手核对 valmod（2 步）与 seg1（2 步）训练记录一致 + 验证读数已变
    if valmod_run["steps"] != seg1["steps"]:
        fail("改 validation 数据改变了训练步记录（留出隔离失效）")
    if Path(valmod_run["_info"]["candidate"]).read_bytes() != Path(
            seg1["_info"]["candidate"]).read_bytes():
        fail("改 validation 数据改变了候选文件（留出隔离失效）")
    if valmod_run["final_params"] != seg1["final_params"]:
        fail("改 validation 数据改变了最终参数（留出隔离失效）")
    if valmod_run["validation"][0]["mean_window_loss"] == seg1["validation"][0]["mean_window_loss"]:
        fail("改 validation 数据未改变验证读数（验证集未真正被读）")

    # 7) Adam 一档：公式对拍 + 首步动力学 + 候选
    adam_run = run_train("adam_run", data_root=data_root, split=split_path,
                         window=K_MAIN, burnin=B_MAIN, optimizer="adam", lr=ADAM_LR,
                         steps=2)
    log_ev.append(adam_run["_log"])
    adam_errs = check_optimizer_steps(adam_run)
    if adam_errs:
        fail("Adam 优化器参考不符: " + "; ".join(adam_errs))
    adam_cand_errs = check_candidate_matches(adam_run, Path(adam_run["_info"]["candidate"]))
    if adam_cand_errs:
        fail("Adam 候选: " + "; ".join(adam_cand_errs))
    adam_drop_errs = check_loss_decreased(adam_run["train_evals"][0]["mean_window_loss"],
                                          adam_run["train_evals"][-1]["mean_window_loss"])
    if adam_drop_errs:
        fail("Adam train loss: " + "; ".join(adam_drop_errs))
    adam_ck = parse_checkpoint_file(Path(adam_run["_info"]["checkpoint"]))
    if any(x != 0.0 for x in adam_ck.get("adam_m", [])) is False:
        fail("Adam checkpoint m 全 0（状态未持久）")
    adam_moved = {k: float(adam_run["final_params"][k]) - float(adam_run["initial_params"][k])
                  for k in SEMANTIC_KEYS}
    if abs(adam_moved["sharpness"]) <= 1e-6:
        fail("Adam sharpness 未更新")
    readings["checks"]["adam"] = {
        "initial_params": adam_run["initial_params"],
        "final_params": adam_run["final_params"], "param_deltas": adam_moved,
        "train_eval_initial": adam_run["train_evals"][0]["mean_window_loss"],
        "train_eval_final": adam_run["train_evals"][-1]["mean_window_loss"],
        "optimizer_ref_ok": True, "candidate_ok": True,
        "checkpoint_adam_m": adam_ck.get("adam_m"),
        "checkpoint_adam_v": adam_ck.get("adam_v"),
        "log": adam_run["_log"],
    }

    # 8) 反锚：正式 loss 红线（--loss l2 / λ=0 拒；diagnostic 放行但 formal=false）
    rej_l2 = run_train("reject_loss_l2", data_root=data_root, split=split_path,
                       extra=["--loss", "l2"], expect_rc=2, steps=1)
    rej_lam0 = run_train("reject_lambda0", data_root=data_root, split=split_path,
                         extra=["--temporal-weight", "0"], expect_rc=2, steps=1)
    for tag, info, frag in (("loss=l2", rej_l2, "l2"), ("lambda=0", rej_lam0, "temporalWeight=0")):
        text = Path(info["log"]).read_text(encoding="utf-8")
        if frag not in text:
            fail(f"正式训练 {tag} 拒绝日志未点名 {frag}: {info['log']}")
    diag_l2 = run_train("diag_loss_l2", data_root=data_root, split=split_path,
                        extra=["--loss", "l2", "--allow-nonformal-loss"], steps=1)
    if diag_l2["formal"]:
        fail("diagnostic --loss l2 结果 formal 应为 false")
    if float(diag_l2["effective_lambda"]) != 0.0:
        fail("diagnostic --loss l2 effective_lambda 应为 0")
    diag_lam0 = run_train("diag_lambda0", data_root=data_root, split=split_path,
                          extra=["--temporal-weight", "0", "--allow-nonformal-loss"], steps=1)
    if diag_lam0["formal"]:
        fail("diagnostic λ=0 结果 formal 应为 false")
    if float(diag_lam0["effective_lambda"]) != 0.0:
        fail("diagnostic λ=0 effective_lambda 应为 0")
    log_ev += [rej_l2["log"], rej_lam0["log"], diag_l2["_log"], diag_lam0["_log"]]
    readings["checks"]["loss_redline"] = {
        "reject_loss_l2": {"rejected": True, "log": rej_l2["log"]},
        "reject_lambda0": {"rejected": True, "log": rej_lam0["log"]},
        "diagnostic_loss_l2_formal": diag_l2["formal"],
        "diagnostic_lambda0_formal": diag_lam0["formal"],
    }

    # 9) 反锚：split 重叠 / 未知 / 未登记序列 / 窗口越界 / candidate runtime.lua
    rej_overlap = run_train("reject_split_overlap", data_root=data_root,
                            split=overlap_split, steps=1, expect_rc=2)
    rej_unknown = run_train("reject_split_unknown", data_root=data_root,
                            split=missing_split, steps=1, expect_rc=2)
    rej_extra = run_train("reject_unlisted_seq", data_root=root_extra, split=split_path,
                          steps=1, expect_rc=2)
    rej_window = run_train("reject_window_bounds", data_root=data_root, split=split_path,
                           extra=["--start-frame", "999"], steps=1, expect_rc=2)
    rej_cand = run_train("reject_candidate_runtime", data_root=data_root, split=split_path,
                         extra=["--candidate-out", str(RUNTIME_LUA)], steps=1, expect_rc=2)
    rej_cand_dir = run_train("reject_candidate_dir", data_root=data_root, split=split_path,
                             candidate_out=RUNS, steps=1, expect_rc=2)
    rej_badframe = run_train("reject_bad_frame", data_root=root_badframe, split=split_path,
                             steps=1, expect_rc=2)
    for tag, info, frag in (
            ("split_overlap", rej_overlap, "重叠"),
            ("split_unknown", rej_unknown, "未知"),
            ("unlisted_seq", rej_extra, "未在 split 登记"),
            ("window_bounds", rej_window, "没有合法窗口"),
            ("candidate_runtime", rej_cand, "runtime.lua"),
            ("bad_frame", rej_badframe, "GT")):
        text = Path(info["log"]).read_text(encoding="utf-8")
        if frag not in text:
            fail(f"反锚 {tag} 日志缺片段 {frag!r}: {info['log']}")
    log_ev += [rej_overlap["log"], rej_unknown["log"], rej_extra["log"],
               rej_window["log"], rej_cand["log"], rej_cand_dir["log"],
               rej_badframe["log"]]
    if RUNTIME_LUA.read_bytes() != runtime_before:
        fail("训练改了仓库 configs/runtime.lua（禁止改交付配置/默认）")
    readings["checks"]["split_and_candidate_redlines"] = {
        "split_overlap_rejected": True, "split_unknown_rejected": True,
        "unlisted_sequence_rejected": True, "window_bounds_rejected": True,
        "candidate_runtime_lua_rejected": True, "candidate_dir_unwritable_rejected": True,
        "bad_frame_rejected": True, "runtime_lua_unchanged": True,
        "logs": [rej_overlap["log"], rej_unknown["log"], rej_extra["log"],
                 rej_window["log"], rej_cand["log"], rej_cand_dir["log"],
                 rej_badframe["log"]],
    }

    # 10) 反锚：K=1 detach 冒充 K=2（复用 --ablate no-dgrad）相对正常 K=2 必红
    nodgrad = run_train("ablate_no_dgrad", data_root=data_root, split=split_path,
                        window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR,
                        steps=1, extra=["--ablate", "no-dgrad"])
    log_ev.append(nodgrad["_log"])
    normal_step0 = base_run["steps"][0]
    nd_step0 = nodgrad["steps"][0]
    g_norm = float(normal_step0["semantic_grads"][5])
    g_nd = float(nd_step0["semantic_grads"][5])
    red, rel = check_nodgrad_diff(g_norm, g_nd)
    if not red:
        fail(f"no-dgrad 反锚未红: normal={g_norm!r} no-dgrad={g_nd!r} rel={rel:.3%}")
    if normal_step0["params_after"]["sharpness"] == nd_step0["params_after"]["sharpness"]:
        fail("no-dgrad 参数步进与正常 K=2 相同（反锚未红）")
    readings["checks"]["k1_impersonation"] = {
        "normal_grad": g_norm, "no_dgrad": g_nd, "rel": rel,
        "rejected": True, "param_after_normal": normal_step0["params_after"]["sharpness"],
        "param_after_nodgrad": nd_step0["params_after"]["sharpness"],
        "log": nodgrad["_log"],
    }

    # 11) K=1 dev 对照 + K=4 可选读数
    k1_run = run_train("k1_control", data_root=data_root, split=split_path,
                       window=1, burnin=0, optimizer="sgd", lr=SGD_LR, steps=1)
    log_ev.append(k1_run["_log"])
    if not k1_run["dev_control_k1"]:
        fail("K=1 结果未标 dev_control_k1")
    if any(t for s in k1_run["steps"] for t in s["temporal_active"]):
        fail("K=1 B=0 单帧不应激活时域项")
    k4_run = run_train("k4_optional", data_root=data_root, split=split_path,
                       window=4, burnin=0, optimizer="sgd", lr=SGD_LR, steps=1)
    log_ev.append(k4_run["_log"])
    k4_ta = k4_run["steps"][0]["temporal_active"]
    if k4_ta != [False, True, True, True]:
        fail(f"K=4 temporal_active 形态不符: {k4_ta}")
    b1_run = run_train("k2_burnin1", data_root=data_root, split=split_path,
                       window=2, burnin=1, optimizer="sgd", lr=SGD_LR, steps=1)
    log_ev.append(b1_run["_log"])
    b1_ta = b1_run["steps"][0]["temporal_active"]
    if b1_ta != [True, True]:
        fail(f"K=2 B=1 temporal_active 形态不符（burn-in 帧不应进入窗口）: {b1_ta}")
    if len(b1_run["steps"][0]["frame_losses"]) != 2:
        fail("K=2 B=1 窗口帧数 ≠ 2")
    readings["checks"]["k1_k4"] = {
        "k1": {"step_loss": k1_run["steps"][0]["window_loss"],
               "grad_norm": k1_run["steps"][0]["grad_norm_pre"],
               "sharpness": k1_run["steps"][0]["params_after"]["sharpness"],
               "dev_control_k1": k1_run["dev_control_k1"], "log": k1_run["_log"]},
        "k4": {"step_loss": k4_run["steps"][0]["window_loss"],
               "grad_norm": k4_run["steps"][0]["grad_norm_pre"],
               "sharpness": k4_run["steps"][0]["params_after"]["sharpness"],
               "temporal_active": k4_ta, "log": k4_run["_log"]},
        "burnin1": {"step_loss": b1_run["steps"][0]["window_loss"],
                    "grad_norm": b1_run["steps"][0]["grad_norm_pre"],
                    "temporal_active": b1_ta, "window_frames": 2,
                    "log": b1_run["_log"]},
    }

    # 12) 梯度裁剪读数（阈值低于正常范数：clipped=true、post<=阈值、公式对拍）
    clip = run_train("grad_clip", data_root=data_root, split=split_path,
                     window=K_MAIN, burnin=B_MAIN, optimizer="sgd", lr=SGD_LR,
                     steps=1, extra=["--grad-clip", "1e-5"])
    log_ev.append(clip["_log"])
    cs = clip["steps"][0]
    if not cs["grad_clipped"] or abs(cs["grad_norm_post"] - 1e-5) > 1e-9:
        fail(f"梯度裁剪读数异常: clipped={cs['grad_clipped']} post={cs['grad_norm_post']}")
    clip_errs = check_optimizer_steps(clip)
    if clip_errs:
        fail("梯度裁剪优化器参考不符: " + "; ".join(clip_errs))
    readings["checks"]["grad_clip"] = {
        "norm_pre": cs["grad_norm_pre"], "threshold": cs["grad_clip_threshold"],
        "scale": cs["grad_scale"], "norm_post": cs["grad_norm_post"],
        "clipped": cs["grad_clipped"], "optimizer_ref_ok": True, "log": clip["_log"],
    }

    # 13) 复核所有真跑日志里的 runtime.lua 未被改动 + 汇总
    if RUNTIME_LUA.read_bytes() != runtime_before:
        fail("运行后 configs/runtime.lua 被改动")
    readings["summary"] = {
        "sgd_train_drop": train_drop,
        "sgd_initial_params": init_p, "sgd_final_params": fin_p,
        "sgd_param_deltas": moved,
        "sgd_run_sha": base_run["run_sha"],
        "adam_final_params": adam_run["final_params"],
        "determinism_candidate_sha": readings["checks"]["determinism"]["candidate_sha"],
        "nodgrad_rel": rel,
        "k1_grad_norm": readings["checks"]["k1_k4"]["k1"]["grad_norm"],
        "k4_grad_norm": readings["checks"]["k1_k4"]["k4"]["grad_norm"],
        "burnin1_grad_norm": readings["checks"]["k1_k4"]["burnin1"]["grad_norm"],
        "runtime_lua_sha256": hashlib.sha256(runtime_before).hexdigest(),
        "memory_total_bytes": base_run.get("memory", {}).get("totalAllocatedBytes"),
    }
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2, ensure_ascii=False),
                                       encoding="utf-8")
    print(f"[training_sequence_check] SGD K=2 B=0 train loss {tr_ev[0]['mean_window_loss']:.8g} "
          f"-> {tr_ev[-1]['mean_window_loss']:.8g} (drop {train_drop:.3g}); "
          f"sharpness {init_p['sharpness']} -> {fin_p['sharpness']}")
    print(f"[training_sequence_check] val loss {base_run['validation'][0]['mean_window_loss']:.8g} "
          f"-> {base_run['validation'][-1]['mean_window_loss']:.8g}; "
          f"independent val window0={val_indep['loss_window']:.8g}")
    print(f"[training_sequence_check] determinism run_sha={base_run['run_sha'][:16]} "
          f"candidate_sha={readings['checks']['determinism']['candidate_sha'][:16]} "
          f"resume_equiv=OK")
    print(f"[training_sequence_check] no-dgrad rel={rel:.3%} (red); "
          f"loss/l2/lambda0/split/candidate redlines all rejected")
    print(f"[training_sequence_check] PASS（readings={OUT/'readings.json'}）")
    return 0


# ══════════════════════════════════════════════════════════════ CPU selftest
def selftest() -> int:
    tests = 0

    def expect(cond: bool, msg: str) -> None:
        if not cond:
            raise CheckError(msg)

    # 1. 训练配置红线模型正反锚
    good = {"loss": "l2_temporal", "temporal_weight": 0.05, "window": 2, "burnin": 0,
            "candidate_out": "x.lua", "optimizer": "sgd", "lr": 1.0, "steps": 1}
    expect(validate_train_config_model(good) == [], "合法配置被拒")
    expect(any("l2" in e for e in validate_train_config_model({**good, "loss": "l2"})),
           "loss=l2 未被拒")
    expect(any("temporalWeight=0" in e for e in validate_train_config_model(
        {**good, "temporal_weight": 0.0})), "λ=0 未被拒")
    expect(validate_train_config_model(
        {**good, "loss": "l2", "allow_nonformal": True}) == [],
        "diagnostic loss=l2 未放行")
    expect(any("runtime.lua" in e for e in validate_train_config_model(
        {**good, "candidate_out": "configs/runtime.lua"})), "runtime.lua 候选未拒")
    expect(validate_train_config_model({**good, "window": 0}) != [], "window=0 未拒")
    tests += 6

    # 2. 优化器参考（SGD sharpness 闭式 + Adam 首步 + 域 clamp + 结构零不动）
    base = list(ok.DEFAULT_VALUES)
    grads = [0.0, 0.0, 0.0, 0.0, 0.0, -1e-4]
    st = ok.new_opt_state()
    out = ok.optimizer_step("sgd", 1.0, base, grads, st)
    expected_sharp = ok.f32(ok.f32(base[5]) - float(ok.f32(1.0)) * ok.f32(-1e-4))
    expect(ok.bits_of_f32(out[5]) == ok.bits_of_f32(expected_sharp), "SGD sharpness 闭式不符")
    expect(out[:5] == base[:5], "SGD 零梯度位被改动")
    ast = ok.new_opt_state()
    aout = ok.optimizer_step("adam", 0.001, base, grads, ast)
    expected_adam = ok.f32(0.2 + 0.001 * 1e-4 / (1e-4 + 1e-8))
    expect(abs(aout[5] - expected_adam) <= 2e-7, "Adam 首步方向/步幅不符")
    expect(abs(aout[5]) <= 1.0, "Adam 更新越出 sharpness 域")
    tests += 4

    # 3. 候选匹配/不匹配/缺失 + checkpoint 对拍
    res = {"optimizer": "sgd", "step_count": 2, "learning_rate": ok.f32(1.0),
           "final_params": {k: v for k, v in zip(SEMANTIC_KEYS, base)}}
    ctext = ok.format_candidate_text("sgd", 1.0, 2, base)
    expect(check_candidate_matches(res, None, ctext) == [], "合法候选被判红")
    bad = base[:]
    bad[5] = ok.f32(0.9)
    expect(check_candidate_matches(res, None,
                                   ok.format_candidate_text("sgd", 1.0, 2, bad)) != [],
           "候选数值不匹配未判红")
    expect(check_candidate_matches(res, OUT / "_nope.lua", None) != [], "候选缺失未判红")
    ck = parse_checkpoint_text(
        "knodax-training-checkpoint v1\n"
        "optimizer sgd\n"
        "learning_rate 1\n"
        "step_count 2\n"
        "adam_beta1_pow 1\n"
        "adam_beta2_pow 1\n"
        "adam_m 0 0 0 0 0 0\n"
        "adam_v 0 0 0 0 0 0\n"
        "config l2_temporal 2 0 2 0 0.05000000074505806 3\n"
        + "".join(f"param {k} {ok.f32(v)!r}\n" for k, v in zip(SEMANTIC_KEYS, base)))
    expect(check_checkpoint_matches(res, ck) == [], "合法 checkpoint 被判红")
    bad_ck = json.loads(json.dumps(ck))
    bad_ck["params"]["sharpness"] = ok.f32(0.9)
    expect(check_checkpoint_matches(res, bad_ck) != [], "checkpoint 参数不匹配未判红")
    tests += 5

    # 4. loss 下降 / no-dgrad 差异分类
    expect(check_loss_decreased(1.0, 0.9) == [], "正常 loss 下降被判红")
    expect(check_loss_decreased(1.0, 1.0001) != [], "loss 上升未判红")
    red, rel = check_nodgrad_diff(-1.0e-4, -0.6e-4)
    expect(red and rel > 0.02, "no-dgrad 35% 差异未判红")
    red2, _ = check_nodgrad_diff(-1.0e-4, -0.999e-4)
    expect(not red2, "no-dgrad 0.1% 差异误判红")
    tests += 4

    # 5. 验证读数：合法/伪造（抄训练集）/错序列
    vgood = {
        "validation_sequences": ["val_seq"],
        "validation": [{"step": 0, "count": 2, "total_window_loss": 0.3,
                        "windows": [
                            {"sequence": "val_seq", "window_loss": 0.1,
                             "frame_losses": [0.04, 0.06]},
                            {"sequence": "val_seq", "window_loss": 0.2,
                             "frame_losses": [0.08, 0.12]}]}],
    }
    expect(check_validation_readout(vgood, expected_sequences=["val_seq"],
                                    independent_window_loss=0.1) == [],
           "合法验证读数被判红")
    vfake = json.loads(json.dumps(vgood))
    vfake["validation"][0]["windows"][0]["window_loss"] = 0.05
    vfake["validation"][0]["total_window_loss"] = 0.25
    expect(check_validation_readout(vfake, expected_sequences=["val_seq"],
                                    independent_window_loss=0.1) != [],
           "验证读数造假未判红")
    vwrong = json.loads(json.dumps(vgood))
    vwrong["validation"][0]["windows"][0]["sequence"] = "train_seq"
    expect(check_validation_readout(vwrong, expected_sequences=["val_seq"]) != [],
           "验证读数含训练序列未判红")
    tests += 3

    # 6. split 隔离模型（重叠 / 未知键 / 越界）
    def validate_split_model(doc: dict, root_keys: set[str]) -> list[str]:
        errs = []
        if set(doc) - {"schema", "train", "validation"}:
            errs.append("未知根键")
        if doc.get("schema") != "gt-split-v1":
            errs.append("schema")
        tr = doc.get("train") or []
        va = doc.get("validation") or []
        if not tr or not va:
            errs.append("空列表")
        if set(tr) & set(va):
            errs.append("重叠")
        for x in tr + va:
            if x not in root_keys:
                errs.append(f"未知序列: {x}")
        return errs
    expect(validate_split_model({"schema": "gt-split-v1", "train": ["a"], "validation": ["b"]},
                                {"a", "b"}) == [], "合法 split 模型被判红")
    expect("重叠" in validate_split_model(
        {"schema": "gt-split-v1", "train": ["a"], "validation": ["a"]}, {"a"}), "重叠未判红")
    expect(any("未知序列" in e for e in validate_split_model(
        {"schema": "gt-split-v1", "train": ["a"], "validation": ["z"]}, {"a"})), "未知序列未判红")
    tests += 3

    print(f"[training_sequence_check] --selftest PASS（{tests} 组正反锚）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true", help="纯 CPU 自检，毫秒级")
    args = ap.parse_args()
    try:
        return selftest() if args.selftest else real_run()
    except CheckError as exc:
        print(f"\033[1;31m[training_sequence_check] FAIL:\033[0m {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
