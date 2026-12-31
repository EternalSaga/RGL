#!/usr/bin/env python3
"""training_optimizer_check —— 阶段 3B-2b-4 dev-only K=1 host 优化器闭环真 GPU 夹具
（stdlib-only）。

口径（判据本体在引擎内；本脚本只编排/对拍）：
  1. 合成 `gt-dynamic-seq-v1` 数据集（输出分辨率 320x180、rgba32_sfloat KDXRAW01 GT）；
  2. staging 配置（`aa=fsr` + `temporal=false` + `jitter=false` + `subsystems.lua` 声明
     `training` + `training.lua enabled=true` + dev-only optimizer 键）；
  3. 真 GPU 跑五组独立进程：
     · `hot_off`（optimizer=none）：读回 base（loss0 + training_dparams_readout），随后在
       运行中把 staging `runtime.lua` 的 `fsr.tunables.sharpness` 改为 0.9 并等
       `hot_reload: runtime.lua 已套用 fsr.tunables`，再读回 → 门关热重载仍生效
       （loss2 必须变且等于 `sharp09` 启动即 0.9 档的 loss）；
     · `sharp09`（optimizer=none + 启动即 sharpness=0.9）：热重载对照参考；
     · `sgd`（optimizer=sgd lr=500 steps=1）：一次真步进（首帧后读回梯度→步进→写
       `upscale_param_buffer`/候选文件）；候选文件 6 个语义参数与「base 读回语义梯度 +
       base 当前参数」按 SGD 公式逐位（f32 位模式）对拍；loss 必须严格下降；随后热重载
       改 `runtime.lua` sharpness=0.9 → 候选文件字节/up (loss/upscale_out) 不变（优化器
       接管写者，live 不覆盖）；候选文件路径与 `runtime.lua` 分开；
     · `sgd_dup`（同配置另一独立进程）：候选文件逐字节一致 + 回读附件 SHA256 逐位一致；
     · `adam`（optimizer=adam lr=0.1 steps=1）：策略可替换；候选文件与独立 double 参考
       首步公式对拍；loss 严格下降；`runtime.lua` 未被引擎改写。
  4. `/state` 只核对既有 9 训练 pass / 17 训练附件（不新增 `/state` 字段/白名单）；
  5. 读数与日志落 `build/training_fixture_optimizer/`（不入 git）。

`--selftest`（纯 CPU，毫秒级）：SGD/Adam 参考更新（sharpness 链式因子、域 clamp、结构零
不动、Adam 首步/多步）、候选文件格式解析/回写期望、配置解析非法变异模型、反锚（梯度
符号翻/漏 sharpness 链式/域不 clamp/漏写候选文件/写者接管失效/两跑不确定/热重载无变化/
loss 不降）必须判红。

退出码：0 = 全部通过；1 = 前置/采集/数值/确定性/反锚任一失败。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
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
OUT = ROOT / "build" / "training_fixture_optimizer"
STAGING = BUILD_KDX / ".training_optimizer_staging"
WIDTH, HEIGHT = 320, 180
READBACK_ATTACHMENTS = ["upscale_out", "training_loss_readout", "training_dparams_readout"]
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

SGD_LR = 500.0
ADAM_LR = 0.1
HOT_SHARPNESS = 0.9

PARAM_KEYS = ["sharpness", "velocity_factor", "reactiveness_scale",
              "shading_change_scale", "accumulation_added_per_frame",
              "min_disocclusion_accumulation"]
# 语义顺序（与 C++ UpscaleOptimizerParamIndex / registry 首期 6 项一致）：
SEMANTIC_KEYS = ["velocity_factor", "reactiveness_scale", "shading_change_scale",
                 "accumulation_added_per_frame", "min_disocclusion_accumulation",
                 "sharpness"]
# 合法域 = UpscaleParamSpec（C++ 侧单源；这里只作对拍模型常量，C++ 单测对账注册表）。
DOMAINS = [(0.0, 1.0), (0.0, math.inf), (0.0, math.inf), (0.0, 1.0), (-1.0, 1.0), (0.0, 1.0)]
_DEFAULT_RAW = [1.0, 1.0, 1.0, 1.0 / 3.0, -1.0 / 3.0, 0.2]

sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402


class CheckError(RuntimeError):
    pass


def f32(x: float) -> float:
    """收窄到 IEEE float32 位模式的值（十进制 double 表示）。"""
    return struct.unpack("<f", struct.pack("<f", x))[0]


def f32_bits(x: float) -> int:
    return struct.unpack("<I", struct.pack("<f", x))[0]


def bits_of_f32(x: float) -> int:
    return struct.unpack("<I", struct.pack("<f", x))[0]


DEFAULT_VALUES = [f32(v) for v in _DEFAULT_RAW]


def rcas_config_s(sharpness: float) -> float:
    """与主机 `upscaleRcasConfig` 同式（float 域）：s = exp2(-((-2*s)+2))。"""
    sharp = f32(sharpness)
    remapped = f32(f32(f32(-2.0) * sharp) + 2.0)
    return f32(2.0 ** (-remapped))


def sharpness_chain_factor(sharpness: float) -> float:
    """主机链式法则因子 `2*ln2*s`（float 域，单源 = upscaleSharpnessChainFactor）。"""
    two_ln2 = f32(f32(2.0) * f32(math.log(2.0)))
    return f32(two_ln2 * rcas_config_s(sharpness))


def semantic_grads_from_readout(readout: list[float], sharpness: float) -> list[float]:
    """training_dparams_readout 12 float → 6 语义梯度（f32；sharpness 链式换算）。"""
    grads = [f32(readout[i]) for i in range(5)]
    grad_sharp = f32(f32(readout[5]) * sharpness_chain_factor(sharpness))
    return grads + [grad_sharp]


def clamp_to_domain(index: int, value: float) -> float:
    lo, hi = DOMAINS[index]
    if value < lo:
        return lo
    if value > hi:
        return hi
    return value


def new_opt_state() -> dict:
    return {"m": [0.0] * 6, "v": [0.0] * 6, "b1pow": 1.0, "b2pow": 1.0, "steps": 0}


def optimizer_step(kind: str, lr: float, values: list[float], grads: list[float],
                   state: dict, beta1: float = 0.9, beta2: float = 0.999,
                   eps: float = 1e-8) -> list[float]:
    """镜像 C++ `upscaleOptimizerStep`（double 域算 + f32 收窄 + 域 clamp；分句不 FMA）。"""
    if kind not in ("sgd", "adam"):
        return list(values)
    lr_d = float(f32(lr))
    state["steps"] += 1
    if kind == "adam":
        state["b1pow"] *= beta1
        state["b2pow"] *= beta2
    out: list[float] = []
    for i in range(6):
        g = float(f32(grads[i]))
        if not math.isfinite(g):
            g = 0.0
        old = float(f32(values[i]))
        if kind == "sgd":
            scaled = lr_d * g
            theta = old - scaled
        else:
            m1 = beta1 * state["m"][i]
            m2 = (1.0 - beta1) * g
            mm = m1 + m2
            g2 = g * g
            v1 = beta2 * state["v"][i]
            v2 = (1.0 - beta2) * g2
            vv = v1 + v2
            state["m"][i] = mm
            state["v"][i] = vv
            mhat = mm / (1.0 - state["b1pow"])
            vhat = vv / (1.0 - state["b2pow"])
            step = lr_d * mhat / (math.sqrt(vhat) + eps)
            theta = old - step
        theta = clamp_to_domain(i, theta)
        narrowed = f32(theta)
        if not math.isfinite(narrowed):
            narrowed = f32(values[i])
        out.append(narrowed)
    return out


def values_in_key_order(semantic_values: list[float]) -> dict[str, float]:
    return {key: semantic_values[i] for i, key in enumerate(SEMANTIC_KEYS)}


def format_candidate_text(kind: str, lr: float, step: int,
                          semantic_values: list[float]) -> str:
    """模型候选文本（行格式与 C++ `upscaleTrainingCandidateText` 同构）。"""
    lines = ["-- knodax training candidate parameters (dev-only; never auto-loaded)",
             f"-- optimizer = {kind}, step = {step}, learning_rate = {f32(lr)!r}",
             "return {"]
    by_key = values_in_key_order(semantic_values)
    for key in PARAM_KEYS:
        lines.append(f"    {key} = {by_key[key]!r},")
    lines.append("}")
    return "\n".join(lines) + "\n"


_NUM_RE = re.compile(r"^[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?$")


def parse_candidate_text(text: str) -> dict:
    """解析候选参数文本（6 键必须齐且不重复；值 = f32；返回语义序 list + 注释头字段）。"""
    values: dict[str, float] = {}
    header = ""
    for raw in text.splitlines():
        line = raw.strip()
        if not line:
            continue
        if line.startswith("--"):
            if "optimizer =" in line:
                header = line
            continue
        if line == "return {" or line == "}":
            continue
        m = re.match(r"^([a-z_]+)\s*=\s*([^,]+),?$", line)
        if not m:
            raise CheckError(f"候选文件行无法解析: {raw!r}")
        key, token = m.group(1), m.group(2).strip()
        if key not in PARAM_KEYS:
            raise CheckError(f"候选文件未知键: {key}")
        if key in values:
            raise CheckError(f"候选文件重复键: {key}")
        if not _NUM_RE.match(token):
            raise CheckError(f"候选文件数值非法: {key}={token!r}")
        values[key] = f32(float(token))
    missing = [k for k in PARAM_KEYS if k not in values]
    if missing:
        raise CheckError(f"候选文件缺键: {missing}")
    semantic = [values[k] for k in SEMANTIC_KEYS]
    return {"semantic": semantic, "by_key": values, "header": header}


def compare_semantic_bits(expected: list[float], actual: list[float],
                          label: str) -> list[str]:
    errors = []
    for i, key in enumerate(SEMANTIC_KEYS[:min(len(expected), len(actual))]):
        eb, ab = bits_of_f32(expected[i]), bits_of_f32(actual[i])
        if eb != ab:
            errors.append(f"{label}: {key} 位模式不符 expected={expected[i]!r} "
                          f"({eb:#010x}) actual={actual[i]!r} ({ab:#010x})")
    return errors


def check_loss_decrease(base_loss: float, stepped_loss: float, min_drop: float) -> list[str]:
    errors = []
    if not (math.isfinite(base_loss) and math.isfinite(stepped_loss)):
        errors.append(f"loss 非有限: base={base_loss} stepped={stepped_loss}")
        return errors
    drop = base_loss - stepped_loss
    if drop <= 0.0:
        errors.append(f"loss 未下降: base={base_loss!r} stepped={stepped_loss!r} drop={drop!r}")
    elif drop < min_drop:
        errors.append(f"loss 下降过小: drop={drop!r} < {min_drop!r}（量化底噪/步进无效）")
    return errors


# ── 配置模型（selftest 用它验证非法变异；真解析权威 = C++ test_training_config） ──

_ALLOWED_TRAINING_KEYS = {"enabled", "dataset", "frame_index", "loss", "optimizer",
                          "learning_rate", "steps", "candidate_path"}


def validate_training_config_model(cfg: dict) -> list[str]:
    """training.lua 字段模型（与 runtime_config_training.cppm 同判据；selftest 用）。"""
    errs: list[str] = []
    unknown = set(cfg) - _ALLOWED_TRAINING_KEYS
    if unknown:
        errs.append(f"unknown key(s): {sorted(unknown)}")
    enabled = cfg.get("enabled", False)
    if not isinstance(enabled, bool):
        errs.append("enabled must be bool")
        enabled = False
    dataset = cfg.get("dataset", "")
    if not isinstance(dataset, str):
        errs.append("dataset must be string")
    elif enabled and dataset == "":
        errs.append("dataset required when enabled=true")
    loss = cfg.get("loss", "l2")
    if not isinstance(loss, str) or loss != "l2":
        errs.append("loss only supports l2")
    optimizer = cfg.get("optimizer", "none")
    if not isinstance(optimizer, str) or optimizer not in ("none", "sgd", "adam"):
        errs.append(f"optimizer invalid: {optimizer!r}")
        optimizer = "none"
    lr = cfg.get("learning_rate", 0.0)
    lr_present = "learning_rate" in cfg
    if not isinstance(lr, (int, float)) or isinstance(lr, bool):
        errs.append("learning_rate must be number")
        lr = 0.0
    elif not math.isfinite(lr) or lr < 0.0 or lr > 1e6:
        errs.append(f"learning_rate out of [0, 1e6]: {lr!r}")
    steps = cfg.get("steps", 0)
    if not isinstance(steps, int) or isinstance(steps, bool) or steps < 0:
        errs.append(f"steps must be int >= 0: {steps!r}")
    cand = cfg.get("candidate_path", "")
    if "candidate_path" in cfg:
        if not isinstance(cand, str):
            errs.append("candidate_path must be string")
        elif cand == "":
            errs.append("candidate_path must be non-empty")
        elif Path(cand).name == "runtime.lua":
            errs.append("candidate_path must not be runtime.lua")
    if optimizer != "none":
        if not enabled:
            errs.append("optimizer requires enabled=true")
        if not lr_present:
            errs.append("learning_rate required with optimizer")
        elif lr <= 0.0:
            errs.append("learning_rate must be > 0 with optimizer")
        if not isinstance(cand, str) or cand == "":
            errs.append("candidate_path required with optimizer")
    return errs


def check_hot_reload_preserved(loss_before: float, loss_after: float,
                               candidate_before: str, candidate_after: str) -> list[str]:
    """写者接管：优化器参数启用时 live 热重载不得覆盖候选文件/画面 loss。"""
    errors = []
    if bits_of_f32(loss_before) != bits_of_f32(loss_after):
        errors.append(f"热重载后 loss 被覆盖: before={loss_before!r} after={loss_after!r}")
    if candidate_before != candidate_after:
        errors.append("热重载后候选文件被改动（写者接管失效）")
    return errors


def check_runtime_untouched(before: str, after: str) -> list[str]:
    if before != after:
        return ["引擎改写了 runtime.lua（禁止自动改配置/交付默认）"]
    return []


# ── selftest ─────────────────────────────────────────────────────────────────────

def selftest() -> int:
    positives = 0
    anti = 0
    # 阳性 1：SGD 参考（含 sharpness 链式因子）确定性 + 结构零不动。
    base = list(DEFAULT_VALUES)
    readout = [0.0, 0.0, 0.0, 0.0, 0.0, 0.00023020828666631132, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
    grads = semantic_grads_from_readout(readout, base[5])
    if grads[5] == 0.0 or any(grads[i] != 0.0 for i in range(5)):
        raise CheckError(f"selftest 阳性失败：结构零梯度模型不符 {grads}")
    st = new_opt_state()
    sgd_values = optimizer_step("sgd", SGD_LR, base, grads, st)
    st2 = new_opt_state()
    sgd_values2 = optimizer_step("sgd", SGD_LR, base, grads, st2)
    if sgd_values != sgd_values2 or sgd_values[:5] != base[:5]:
        raise CheckError("selftest 阳性失败：SGD 不确定或结构零参数被改动")
    expected_sharp = f32(f32(base[5]) - float(f32(SGD_LR)) * grads[5])
    if bits_of_f32(sgd_values[5]) != bits_of_f32(expected_sharp):
        raise CheckError("selftest 阳性失败：SGD sharpness 更新不符闭式")
    positives += 1
    # 阳性 2：Adam 首步闭式（mhat=g, vhat=g² → -lr*g/(|g|+eps)）+ 多步确定性。
    grads_clean = [0.1, -0.02, 0.03, 0.0, -0.04, 0.005]
    ast = new_opt_state()
    adam1 = optimizer_step("adam", ADAM_LR, base, grads_clean, ast)
    for i in range(6):
        g = float(f32(grads_clean[i]))
        if g == 0.0:
            exp = f32(base[i])
        else:
            lr_d = float(f32(ADAM_LR))
            exp = f32(base[i] - lr_d * g / (abs(g) + 1e-8))
        if bits_of_f32(adam1[i]) != bits_of_f32(exp):
            raise CheckError(f"selftest 阳性失败：Adam 首步[{i}] 不符闭式 {adam1[i]!r} vs {exp!r}")
    ast_a, ast_b = new_opt_state(), new_opt_state()
    a_vals, b_vals = list(base), list(base)
    for _ in range(3):
        a_vals = optimizer_step("adam", ADAM_LR, a_vals, grads_clean, ast_a)
        b_vals = optimizer_step("adam", ADAM_LR, b_vals, grads_clean, ast_b)
    if a_vals != b_vals or ast_a != ast_b:
        raise CheckError("selftest 阳性失败：Adam 多步不确定")
    positives += 1
    # 阳性 3：域 clamp（大 lr 推越界落域界）。
    big = optimizer_step("sgd", 1.0e6, base, [1.0, -1.0, 1.0, 1.0, 1.0, 1.0], new_opt_state())
    if big[0] != 0.0 or big[1] <= 0.0 or big[2] != 0.0 or big[3] != 0.0 \
            or big[4] != -1.0 or big[5] != 0.0:
        raise CheckError(f"selftest 阳性失败：域 clamp 结果 {big}")
    positives += 1
    # 阳性 4：候选文本格式/回写期望/确定性。
    text = format_candidate_text("sgd", SGD_LR, 1, sgd_values)
    parsed = parse_candidate_text(text)
    if compare_semantic_bits(sgd_values, parsed["semantic"], "selftest"):
        raise CheckError("selftest 阳性失败：候选文本 round-trip 不符")
    if parse_candidate_text(format_candidate_text("sgd", SGD_LR, 1, sgd_values)) != parsed:
        raise CheckError("selftest 阳性失败：候选文本不确定")
    positives += 1
    # 阳性 5：配置合法基线 + 非法变异模型必须被拒。
    good_cfg = {"enabled": True, "dataset": "x", "optimizer": "sgd", "learning_rate": 500,
                "steps": 1, "candidate_path": "build/c.lua"}
    if validate_training_config_model(good_cfg):
        raise CheckError("selftest 阳性失败：合法配置模型被判红")
    bad_mutations = [
        {**good_cfg, "bogus": 1},
        {**good_cfg, "optimizer": "rmsprop"},
        {**good_cfg, "enabled": False},
        {**good_cfg, "learning_rate": 0},
        {k: v for k, v in good_cfg.items() if k != "learning_rate"},
        {**good_cfg, "learning_rate": float("nan")},
        {**good_cfg, "learning_rate": 2e6},
        {**good_cfg, "steps": -1},
        {**good_cfg, "steps": 1.5},
        {k: v for k, v in good_cfg.items() if k != "candidate_path"},
        {**good_cfg, "candidate_path": ""},
        {**good_cfg, "candidate_path": "configs/runtime.lua"},
    ]
    for i, bad in enumerate(bad_mutations):
        if not validate_training_config_model(bad):
            raise CheckError(f"selftest 反锚失败：非法配置变异 #{i} 没被模型拒")
    positives += 1

    # 反锚 1：梯度符号翻 → 期望/候选对拍必红。
    flipped = list(grads)
    flipped[5] = -flipped[5]
    wrong_val = optimizer_step("sgd", SGD_LR, base, flipped, new_opt_state())
    if not compare_semantic_bits(wrong_val, sgd_values, "anti-sign"):
        raise CheckError("selftest 反锚失败：梯度符号翻没被判红")
    anti += 1
    # 反锚 2：漏 sharpness 链式因子（直接拿 rcasConfigGrad[0]）→ 必红。
    no_chain = list(grads)
    no_chain[5] = f32(readout[5])
    wrong_chain = optimizer_step("sgd", SGD_LR, base, no_chain, new_opt_state())
    if not compare_semantic_bits(wrong_chain, sgd_values, "anti-chain"):
        raise CheckError("selftest 反锚失败：漏 sharpness 链式因子没被判红")
    anti += 1
    # 反锚 3：域不 clamp → 越界必被 compare/clamp 判红。
    unclamped = f32(base[0] - 10.0)
    if bits_of_f32(unclamped) == bits_of_f32(big[0]):
        raise CheckError("selftest 反锚失败：未 clamp 值与域界相同（反例无效）")
    if bits_of_f32(clamp_to_domain(0, unclamped)) != bits_of_f32(big[0]):
        raise CheckError("selftest 反锚失败：clamp 模型自身失效")
    anti += 1
    # 反锚 4：漏写候选文件（缺键/空文本）→ parser 必红。
    for broken in ("", "return {\n}\n", text.replace("    sharpness = ", "    oops = ")):
        try:
            parse_candidate_text(broken)
        except CheckError:
            continue
        raise CheckError("selftest 反锚失败：坏候选文件没被 parser 判红")
    anti += 1
    # 反锚 5：写者接管失效导致热重载覆盖 → 必红（loss 或候选变化）。
    errs = check_hot_reload_preserved(0.21, 0.22, text, text)
    if not errs:
        raise CheckError("selftest 反锚失败：热重载覆盖 loss 没被判红")
    errs = check_hot_reload_preserved(0.21, 0.21, text, text + "x")
    if not errs:
        raise CheckError("selftest 反锚失败：热重载覆盖候选文件没被判红")
    if check_hot_reload_preserved(0.21, 0.21, text, text):
        raise CheckError("selftest 阳性失败：未变化热重载被误判红")
    anti += 1
    # 反锚 6：两跑不确定（候选值/文本漂）→ 必红。
    perturbed = list(sgd_values)
    perturbed[5] = f32(perturbed[5] + 1e-6)
    if format_candidate_text("sgd", SGD_LR, 1, perturbed) == text:
        raise CheckError("selftest 反锚失败：扰动候选文本没变化（确定性判据无牙）")
    if not compare_semantic_bits(sgd_values, perturbed, "anti-nondet"):
        raise CheckError("selftest 反锚失败：两跑漂移没被判红")
    anti += 1
    # 反锚 7：loss 不降/反向 → 必红。
    if not check_loss_decrease(0.231164783, 0.231164783, 1e-7):
        raise CheckError("selftest 反锚失败：loss 持平没被判红")
    if not check_loss_decrease(0.231164783, 0.2312, 1e-7):
        raise CheckError("selftest 反锚失败：loss 上升没被判红")
    if check_loss_decrease(0.231164783, 0.231161, 1e-7):
        raise CheckError("selftest 阳性失败：loss 明显下降被误判红")
    anti += 1
    print(f"[training_optimizer_check] selftest PASS（阳性 {positives} + 反锚 {anti}）")
    return 0


# ── 真 GPU 夹具零件 ──────────────────────────────────────────────────────────────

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


def decode_f32(payload: bytes) -> list[float]:
    if len(payload) % 4 != 0:
        raise CheckError("rgba32 payload 不是 4B 对齐")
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


def write_dataset(root: Path, w: int, h: int) -> None:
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


def insert_sharpness_tunable(runtime_path: Path, sharpness: float) -> None:
    """在 staging runtime.lua 的 fsr 块里直写 `tunables = { sharpness = ... }`。"""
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


def write_training_lua(path: Path, dataset: Path, optimizer: str | None,
                       learning_rate: float | None = None, steps: int | None = None,
                       candidate_path: str | None = None) -> None:
    lines = ["--!role config engine", "return {",
             "    enabled = true,",
             f'    dataset = "{dataset.as_posix()}",',
             "    frame_index = 0,",
             '    loss = "l2",']
    if optimizer is not None:
        lines.append(f'    optimizer = "{optimizer}",')
        lines.append(f"    learning_rate = {learning_rate!r},")
        lines.append(f"    steps = {steps},")
        lines.append(f'    candidate_path = "{candidate_path}",')
    lines.append("}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def stage_training_configs(dataset: Path, port: int, sharpness: float | None,
                           optimizer: str | None = None,
                           learning_rate: float | None = None,
                           steps: int | None = None,
                           candidate_path: str | None = None) -> None:
    smoke.STAGING = STAGING
    smoke.stage_configs(from_build=False, size=(WIDTH, HEIGHT), render_scale=None, aa="fsr",
                        fsr_temporal=False, fsr_jitter=False, rpc_port=port)
    smoke.patch_lua(STAGING / "diagnostics.lua", "config_reload", "true")
    # 使帧内容逐帧逐位相同（不靠帧号）：关 ReSTIR 实时 GI / 形状去噪尾 + sim 确定性步。
    # 否则 RTGI/denoise 的历史收敛让每帧 loss/梯度不同，跨进程同帧对比与「单步 loss 下降」
    # 都会被内容漂移掩盖（实测未关时 frame1 loss 0.2455 vs frame7 0.2312）。
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.realtime", "false")
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.denoise_shape", "false")
    smoke.patch_lua(STAGING / "runtime.lua", "rtgi.denoise_split_tail", "false")
    smoke.patch_lua(STAGING / "sim.lua", "mode", '"deterministic"')
    (STAGING / "subsystems.lua").write_text(
        '--!role config engine\nreturn {\n'
        '    { name = "shader_playground", config = "playground.lua" },\n'
        '    { name = "training", config = "training.lua" },\n'
        '}\n', encoding="utf-8")
    write_training_lua(STAGING / "training.lua", dataset, optimizer, learning_rate, steps,
                       candidate_path)
    if sharpness is not None:
        insert_sharpness_tunable(STAGING / "runtime.lua", sharpness)


class EngineSession:
    """一次 headless 引擎进程：起 RPC → 等帧 → 多次 /readback → 可热改 runtime.lua。"""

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
        env = dict(smoke.engine_env(False))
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
        err_lines = [line for line in log.splitlines() if line.startswith("[error]")]
        if err_lines and not err:
            err = f"引擎日志有 error 行：{err_lines[0]}"
        return err

    def log_text(self) -> str:
        return self.log_path.read_text(encoding="utf-8", errors="replace")

    def state(self) -> dict:
        return smoke.rpc(self.port, "/state", None, timeout=30)

    def readback(self, sub: str) -> dict:
        (self.out_dir / sub).mkdir(parents=True, exist_ok=True)
        reply = smoke.rpc(self.port, "/readback",
                          {"dir": str(self.out_dir / sub), "prefix": "rb_",
                           "attachments": READBACK_ATTACHMENTS}, timeout=60)
        if not reply.get("ok"):
            raise CheckError(f"{self.tag}/{sub}: /readback 回包 !ok: {reply}")
        manifest_path = Path(reply["manifest"])
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        by_name = {a["name"]: self.out_dir / sub / a["file"]
                   for a in manifest["attachments"]}
        for want in READBACK_ATTACHMENTS:
            if want not in by_name:
                raise CheckError(f"{self.tag}/{sub}: /readback 缺附件 {want}")
        return {"manifest": str(manifest_path), "by_name": by_name,
                "shas": {n: sha256_bytes(by_name[n].read_bytes())
                         for n in READBACK_ATTACHMENTS},
                "loss": read_loss(by_name), "readout": read_dparams(by_name)}

    def wait_new_log(self, needle: str, baseline: int, timeout: float = 30.0) -> int:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            count = self.log_text().count(needle)
            if count > baseline:
                return count
            if self.proc and self.proc.poll() is not None:
                raise CheckError(f"{self.tag}: 等待日志 '{needle}' 时引擎退出")
            time.sleep(0.05)
        raise CheckError(f"{self.tag}: {timeout}s 内未出现日志 '{needle}'")


def read_loss(by_name: dict[str, Path]) -> float:
    meta, payload = parse_raw(by_name["training_loss_readout"])
    if (meta["width"], meta["height"]) != (1, 1):
        raise CheckError("training_loss_readout 不是 1x1")
    return decode_f32(payload)[0]


def read_dparams(by_name: dict[str, Path]) -> list[float]:
    meta, payload = parse_raw(by_name["training_dparams_readout"])
    if (meta["width"], meta["height"]) != (3, 1):
        raise CheckError(f"training_dparams_readout 尺寸 {meta['width']}x{meta['height']} ≠ 3x1")
    dp = decode_f32(payload)
    if len(dp) != 12:
        raise CheckError("dparams readout payload 元素数不符")
    return dp


def check_state_caps(state: dict) -> None:
    caps = state.get("capabilities", {})
    pass_names = [p.get("name") for p in caps.get("passes", []) if isinstance(p, dict)]
    att_names = [a.get("name") for a in caps.get("attachments", []) if isinstance(a, dict)]
    for want in EXPECTED_TRAINING_PASSES:
        if want not in pass_names:
            raise CheckError(f"/state 能力段缺训练 pass '{want}'")
    for want in EXPECTED_TRAINING_ATTACHMENTS:
        if want not in att_names:
            raise CheckError(f"/state 能力段缺训练附件 '{want}'")


def hot_modify_runtime_sharpness(new_sharpness: float) -> None:
    """运行中原子替换 staging runtime.lua（写 tunables.sharpness）+ 推 mtime 触发热重载。"""
    path = STAGING / "runtime.lua"
    before = path.stat().st_mtime_ns
    insert_sharpness_tunable(path, new_sharpness)
    tmp = path.with_name(path.name + ".hot.tmp")
    tmp.write_bytes(path.read_bytes())
    os.replace(tmp, path)
    os.utime(path, ns=(before + 10_000_000_000, before + 10_000_000_000))


def check_structural_zero_grads(readout: list[float], label: str) -> None:
    if any(readout[i] != 0.0 for i in range(5)):
        raise CheckError(f"{label}: 静态 temporal=false 配置 5 旋钮梯度应全 0，实际 {readout[:5]}")
    if any(readout[i] != 0.0 for i in range(6, 12)):
        raise CheckError(f"{label}: rcas 尾 3 字段/padding 应全 0，实际 {readout[6:12]}")


def run_hot_off(dataset: Path) -> dict:
    """optimizer=none：base 读回 → 运行中热改 sharpness=0.9 → 再读回（门关热重载生效）。"""
    port = smoke.pick_rpc_port()
    stage_training_configs(dataset, port, sharpness=None, optimizer=None)
    log_path = OUT / "engine_hot_off.log"
    with EngineSession("hot_off", port, log_path, OUT / "hot_off") as s:
        state = s.state()
        check_state_caps(state)
        base = s.readback("base")
        check_structural_zero_grads(base["readout"], "hot_off/base")
        baseline = s.log_text().count("hot_reload: runtime.lua 已套用 fsr.tunables")
        hot_modify_runtime_sharpness(HOT_SHARPNESS)
        s.wait_new_log("hot_reload: runtime.lua 已套用 fsr.tunables", baseline)
        cur = int(s.state().get("frame", 0))
        regress._wait_frame(port, cur + 2, s.proc, 30, poll=0.01, tolerant=True)
        after = s.readback("after")
        live_state = s.state()
    return {"base": base, "after": after, "state": live_state, "log": str(log_path)}


def run_sharp09(dataset: Path) -> dict:
    port = smoke.pick_rpc_port()
    stage_training_configs(dataset, port, sharpness=HOT_SHARPNESS, optimizer=None)
    log_path = OUT / "engine_sharp09.log"
    with EngineSession("sharp09", port, log_path, OUT / "sharp09") as s:
        rb = s.readback("base")
    return {"base": rb, "log": str(log_path)}


def run_optimizer(tag: str, dataset: Path, optimizer: str, lr: float,
                  candidate_name: str) -> dict:
    port = smoke.pick_rpc_port()
    candidate_path = OUT / "candidates" / candidate_name
    if candidate_path.exists():
        candidate_path.unlink()
    stage_training_configs(dataset, port, sharpness=None, optimizer=optimizer,
                           learning_rate=lr, steps=1,
                           candidate_path=candidate_path.as_posix())
    runtime_before = sha256_bytes((STAGING / "runtime.lua").read_bytes())
    log_path = OUT / f"engine_{tag}.log"
    with EngineSession(tag, port, log_path, OUT / tag) as s:
        state = s.state()
        check_state_caps(state)
        rb = s.readback("base")
        candidate_first = candidate_path.read_bytes() if candidate_path.exists() else b""
    runtime_after = sha256_bytes((STAGING / "runtime.lua").read_bytes())
    return {"readback": rb, "candidate_path": candidate_path, "candidate": candidate_first,
            "runtime_before": runtime_before, "runtime_after": runtime_after,
            "log": str(log_path)}


def run_sgd_hot(dataset: Path) -> dict:
    """optimizer=sgd lr/steps=1：步进后运行中热改 runtime.lua → 参数/候选不被覆盖。"""
    port = smoke.pick_rpc_port()
    candidate_path = OUT / "candidates" / "candidate_sgd.lua"
    if candidate_path.exists():
        candidate_path.unlink()
    stage_training_configs(dataset, port, sharpness=None, optimizer="sgd",
                           learning_rate=SGD_LR, steps=1,
                           candidate_path=candidate_path.as_posix())
    log_path = OUT / "engine_sgd.log"
    with EngineSession("sgd", port, log_path, OUT / "sgd") as s:
        state = s.state()
        check_state_caps(state)
        first = s.readback("base")
        candidate_first = candidate_path.read_bytes() if candidate_path.exists() else b""
        candidate_mtime = candidate_path.stat().st_mtime_ns if candidate_path.exists() else 0
        baseline = s.log_text().count("hot_reload: runtime.lua 已套用 fsr.tunables")
        hot_modify_runtime_sharpness(HOT_SHARPNESS)
        s.wait_new_log("hot_reload: runtime.lua 已套用 fsr.tunables", baseline)
        cur = int(s.state().get("frame", 0))
        regress._wait_frame(port, cur + 2, s.proc, 30, poll=0.01, tolerant=True)
        second = s.readback("after")
        live_state = s.state()
        candidate_second = candidate_path.read_bytes() if candidate_path.exists() else b""
        candidate_mtime_after = candidate_path.stat().st_mtime_ns if candidate_path.exists() else 0
    return {"readback": first, "readback_after": second, "candidate_path": candidate_path,
            "candidate": candidate_first, "candidate_after": candidate_second,
            "candidate_mtime": candidate_mtime, "candidate_mtime_after": candidate_mtime_after,
            "state_after": live_state, "log": str(log_path)}


def real_run() -> int:
    if not EXE.is_file():
        raise CheckError(f"缺引擎二进制：{EXE}")
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "candidates").mkdir(parents=True, exist_ok=True)
    dataset = OUT / "dataset"
    write_dataset(dataset, WIDTH, HEIGHT)

    print("[training_optimizer_check] run hot_off（base + 热重载对照）…")
    hot_off = run_hot_off(dataset)
    base_loss = hot_off["base"]["loss"]
    base_readout = hot_off["base"]["readout"]
    base_grads = semantic_grads_from_readout(base_readout, DEFAULT_VALUES[5])
    print(f"  base loss={base_loss:.9g} rcasCfg0Grad={base_readout[5]:.9g} "
          f"sharpGrad={base_grads[5]:.9g}")

    print("[training_optimizer_check] run sharp09（热重载参考）…")
    sharp09 = run_sharp09(dataset)
    loss09 = sharp09["base"]["loss"]
    hot_errors = []
    if bits_of_f32(hot_off["after"]["loss"]) == bits_of_f32(base_loss):
        hot_errors.append("门关热重载没生效：loss 与 base 逐位相同")
    if abs(hot_off["after"]["loss"] - loss09) > 1e-9:
        hot_errors.append(f"门关热重载 loss 与启动即 0.9 参考不符: "
                          f"{hot_off['after']['loss']!r} vs {loss09!r}")
    state_sharp = hot_off["state"].get("fsr", {}).get("tunables", {}).get("sharpness")
    if state_sharp is None or f32(state_sharp) != f32(HOT_SHARPNESS):
        hot_errors.append(f"/state fsr.tunables.sharpness 未反映热重载: {state_sharp!r}")
    if hot_errors:
        raise CheckError("；".join(hot_errors))

    print("[training_optimizer_check] run sgd（步进 + 候选 + 热重载不覆盖）…")
    sgd = run_sgd_hot(dataset)
    sgd_loss = sgd["readback"]["loss"]
    print(f"  sgd loss={sgd_loss:.9g} candidate={sgd['candidate_path']}")
    if not sgd["candidate"]:
        raise CheckError("sgd: 候选参数文件未生成（优化器步进/写文件未发生）")
    parsed_sgd = parse_candidate_text(sgd["candidate"].decode("utf-8"))
    if "optimizer = sgd, step = 1" not in parsed_sgd["header"]:
        raise CheckError(f"sgd: 候选文件头不符: {parsed_sgd['header']!r}")
    sgd_state = new_opt_state()
    sgd_expected = optimizer_step("sgd", SGD_LR, DEFAULT_VALUES, base_grads, sgd_state)
    errors = compare_semantic_bits(sgd_expected, parsed_sgd["semantic"], "sgd candidate")
    if errors:
        raise CheckError("；".join(errors))
    expected_unchanged = compare_semantic_bits(
        DEFAULT_VALUES[:5], parsed_sgd["semantic"][:5], "sgd structural-zero knobs")
    if expected_unchanged:
        raise CheckError("；".join(expected_unchanged))
    loss_errs = check_loss_decrease(base_loss, sgd_loss, 1e-7)
    if loss_errs:
        raise CheckError("sgd: " + "；".join(loss_errs))
    # 热重载不覆盖（写者接管）：候选文件/画面 loss 逐位不变 + live 值确已改成 0.9。
    hot_errs = check_hot_reload_preserved(
        sgd["readback"]["loss"], sgd["readback_after"]["loss"],
        sgd["candidate"].decode("utf-8"), sgd["candidate_after"].decode("utf-8"))
    if sgd["candidate_mtime"] != sgd["candidate_mtime_after"]:
        hot_errs.append("sgd: 热重载后候选文件 mtime 变了（优化器已停步却仍在写文件）")
    if sgd["readback"]["shas"]["upscale_out"] != sgd["readback_after"]["shas"]["upscale_out"]:
        hot_errs.append("sgd: 热重载后 upscale_out 变了（参数缓冲被 live 覆盖）")
    sgd_state_sharp = sgd["state_after"].get("fsr", {}).get("tunables", {}).get("sharpness")
    if sgd_state_sharp is None or f32(sgd_state_sharp) != f32(HOT_SHARPNESS):
        hot_errs.append(f"sgd: /state fsr.tunables.sharpness 未改为 0.9（热重载没真触发，反例无效）: {sgd_state_sharp!r}")
    if hot_errs:
        raise CheckError("；".join(hot_errs))

    print("[training_optimizer_check] run sgd_dup（两跑确定性）…")
    sgd_candidate_bytes = sgd["candidate"]
    sgd_dup = run_optimizer("sgd_dup", dataset, "sgd", SGD_LR, "candidate_sgd.lua")
    det_errors = []
    if sgd_dup["candidate"] != sgd_candidate_bytes:
        det_errors.append("两跑候选文件非逐字节一致")
    for name in READBACK_ATTACHMENTS:
        if sgd_dup["readback"]["shas"][name] != sgd["readback"]["shas"][name]:
            det_errors.append(f"两跑回读附件 '{name}' SHA256 不一致")
    if det_errors:
        raise CheckError("；".join(det_errors))
    # 引擎不得改写 runtime.lua（adam 跑无热重载，用它的 staging 前/后哈希证明）。
    print("[training_optimizer_check] run adam（策略可替换）…")
    adam = run_optimizer("adam", dataset, "adam", ADAM_LR, "candidate_adam.lua")
    adam_loss = adam["readback"]["loss"]
    print(f"  adam loss={adam_loss:.9g} candidate={adam['candidate_path']}")
    if not adam["candidate"]:
        raise CheckError("adam: 候选参数文件未生成")
    parsed_adam = parse_candidate_text(adam["candidate"].decode("utf-8"))
    if "optimizer = adam, step = 1" not in parsed_adam["header"]:
        raise CheckError(f"adam: 候选文件头不符: {parsed_adam['header']!r}")
    adam_state = new_opt_state()
    adam_expected = optimizer_step("adam", ADAM_LR, DEFAULT_VALUES, base_grads, adam_state)
    errors = compare_semantic_bits(adam_expected, parsed_adam["semantic"], "adam candidate")
    if errors:
        raise CheckError("；".join(errors))
    if parsed_adam["semantic"] == parsed_sgd["semantic"]:
        raise CheckError("adam 候选与 sgd 逐位相同（策略没有生效/不可替换）")
    loss_errs = check_loss_decrease(base_loss, adam_loss, 1e-7)
    if loss_errs:
        raise CheckError("adam: " + "；".join(loss_errs))
    runtime_errs = check_runtime_untouched(adam["runtime_before"], adam["runtime_after"])
    if runtime_errs:
        raise CheckError("；".join(runtime_errs))
    # 热重载参考 sanity：sharp09 与 base 必须不同（避免参考本身无效）。
    if bits_of_f32(loss09) == bits_of_f32(base_loss):
        raise CheckError("sharp09 与 base loss 逐位相同（热重载参考无效）")

    readings = {
        "width": WIDTH, "height": HEIGHT,
        "defaults": values_in_key_order(DEFAULT_VALUES),
        "base": {"loss": base_loss, "dparams": base_readout,
                 "shas": hot_off["base"]["shas"], "log": hot_off["log"]},
        "hotReloadOff": {
            "baseLoss": base_loss, "afterLoss": hot_off["after"]["loss"],
            "sharp09Loss": loss09,
            "stateSharpness": state_sharp,
            "afterShas": hot_off["after"]["shas"], "log": hot_off["log"],
        },
        "sgd": {
            "lr": SGD_LR, "loss": sgd_loss, "drop": base_loss - sgd_loss,
            "candidatePath": str(sgd["candidate_path"]),
            "candidateText": sgd["candidate"].decode("utf-8"),
            "candidateSha256": sha256_bytes(sgd["candidate"]),
            "expectedSemantic": sgd_expected,
            "parsedSemantic": parsed_sgd["semantic"],
            "hotReload": {
                "afterLoss": sgd["readback_after"]["loss"],
                "candidateShaAfter": sha256_bytes(sgd["candidate_after"]),
                "candidateMtime": sgd["candidate_mtime"],
                "candidateMtimeAfter": sgd["candidate_mtime_after"],
                "upscaleOutShaBase": sgd["readback"]["shas"]["upscale_out"],
                "upscaleOutShaAfter": sgd["readback_after"]["shas"]["upscale_out"],
                "stateSharpness": sgd_state_sharp,
            },
            "shas": sgd["readback"]["shas"], "log": sgd["log"],
        },
        "sgdDup": {
            "candidateSha256": sha256_bytes(sgd_dup["candidate"]),
            "bitwiseCandidateEqual": sgd_dup["candidate"] == sgd["candidate"],
            "shas": sgd_dup["readback"]["shas"],
            "bitwiseShasEqual": all(
                sgd_dup["readback"]["shas"][n] == sgd["readback"]["shas"][n]
                for n in READBACK_ATTACHMENTS),
            "log": sgd_dup["log"],
        },
        "adam": {
            "lr": ADAM_LR, "loss": adam_loss, "drop": base_loss - adam_loss,
            "candidatePath": str(adam["candidate_path"]),
            "candidateText": adam["candidate"].decode("utf-8"),
            "candidateSha256": sha256_bytes(adam["candidate"]),
            "expectedSemantic": adam_expected,
            "parsedSemantic": parsed_adam["semantic"],
            "runtimeLuaShaBefore": adam["runtime_before"],
            "runtimeLuaShaAfter": adam["runtime_after"],
            "shas": adam["readback"]["shas"], "log": adam["log"],
        },
    }
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2), encoding="utf-8")
    print(f"[training_optimizer_check] PASS loss base={base_loss:.9g} "
          f"sgd={sgd_loss:.9g} (drop={base_loss - sgd_loss:.3g}) "
          f"adam={adam_loss:.9g} (drop={base_loss - adam_loss:.3g}) "
          f"hot09={loss09:.9g} 读数 → {OUT / 'readings.json'}")
    print(f"[training_optimizer_check] 候选 sgd sha={sha256_bytes(sgd['candidate'])[:16]} "
          f"adam sha={sha256_bytes(adam['candidate'])[:16]} "
          f"两跑逐位={sgd_dup['candidate'] == sgd['candidate']}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true", help="纯 CPU 自检（阳性 + 反锚）")
    args = ap.parse_args()
    try:
        if args.selftest:
            return selftest()
        return real_run()
    except CheckError as exc:
        print(f"[training_optimizer_check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
