#!/usr/bin/env python3
"""training_tbptt_check —— 阶段 4 切片 3b dev-only **离线 TBPTT K=2/K=4 真 GPU 夹具**
（stdlib-only）。

判据本体（窗口 loss / prev-out 转置 / 反向链 / dParams）在引擎 shader 与离线执行器
`build/tools/fsr_own_oracle --tbptt`（`tools/fsr_own_oracle/tbptt.cppm`）里；本脚本只做：
  1. 用系统 slangc + 仓内 `shader_recipes.tsv #COMMON` flags 编 dev 辅助 shader
     `tbptt_seed_add.comp.slang`（种子合成：dloss + dgrad；正锚/符号反/缺项反锚共用）；
  2. 合成 `gt-dynamic-seq-v1` 小数据集（320×180、render_scale=1.0 同既有夹具口径）：
     高频纹理色/深度/真实 moving velocity；先跑一遍离线执行器 dump 8 pass 真实前向输出，
     再按 `GT = out + α·(gt_base − out)`（α=0.05）生成最终 GT（GT 残留场随帧高频变化 ⟹
     时域项按 λ_T 主导、且输出半精度量化对 FD 不构成噪声）；identity 变体 α=0
     （GT≡out ⟹ loss/gradients 精确 0）；
  3. **K=2 FD 正锚**（sharpness c=0.15、4 阶 5 点 h=0.05 raw FD 对同一窗口输入/GT/velocity；
     每点独立进程重算）：
       · K=2 解析（窗口 dParams 累加 + 主机 sharpness 链式法则）vs FD：rel ≤ 2%
         （阈值 = 既有 `tools/training_rcas_grad_check.py` 的 rel_tol=0.02；本数据集实测
         <0.3%，留 ~7× 余量；不靠压行/假绿）；
       · K=1 detach 冒充（`--ablate no-dgrad`）vs 同一 FD：必红（实测 >30%）；
         并证明 K=2 解析 ≠ K=1 解析（差 = 切片 3a prev_out 跨帧边贡献）；
       · sign-flip / self-frame / next-frame（错帧）GPU 变异必红；
       · identity（GT≡out）：loss/gradients 精确 0、重放逐位一致；
       · burn-in=1：warmup 无梯度；窗口首帧 prev_out 边界 detach → 用 `--fixed-prev-out`
         冻结边界后 FD 与解析一致；不冻结（full FD）差异显著（>2%）；`leak-prewindow`
         反锚（burn-in 帧多累一次反向链）必红且匹配 full FD（证明边界有牙）；
       · K 槽状态缓存：每次真跑 `--verify-replay` 重放 out 与原 out 快照逐位一致；
         `wrong-state-slot`/`no-restore` GPU 变异 replay 必红（wrong-state-slot 在
         burn-in=1 下同时对 FD 判红）；
       · 两跑（独立进程）`result_sha` 与 dump 文件逐字节一致（跨帧 dParams 固定序累加）；
       · K=4：同 harness 参数化窗口 K=4（burnin=0/1）FD 正锚 + 反锚；
  4. 显存读数：`--memory-probe 640x360/1280x720` 实建全部 VkImage/VkBuffer 后按
     `VkMemoryRequirements.allocationSize` 求和（render_scale=1.0；不计驱动内部开销/
     描述符堆），给每帧状态槽、窗口 K=2/4 缓存与总分配。
  5. 读数/日志落 `build/training_fixture_tbptt/readings.json` + `logs/*.log`。

`--selftest`（纯 CPU，毫秒级）：5 点 FD 公式对 4 次多项式精确、FD 判定正反锚分类、
KDXRAW01 往返编码、identity 判据零阈值逻辑、跨帧差分类逻辑。

退出码：0 = 全部通过；1 = 任一断言/采集/数值/反锚失败。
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
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "build" / "tools" / "fsr_own_oracle"
OUT = ROOT / "build" / "training_fixture_tbptt"
RUNS = OUT / "runs"
LOGS = OUT / "logs"
DATASETS = OUT / "datasets"
RECIPES = ROOT / "build" / "kdx" / "generated_shaders" / "shader_recipes.tsv"
SEED_SRC = ROOT / "tools" / "fsr_own_oracle" / "tbptt_seed_add.comp.slang"
SEED_SPV = ROOT / "build" / "tbptt_shaders" / "tbptt_seed_add.comp.spv"
SHADER_DIR = ROOT / "build" / "kdx" / "generated_shaders"

sys.path.insert(0, str(ROOT / "tools"))
import training_temporal_loss_check as base  # noqa: E402
import slang_locator  # noqa: E402

WIDTH, HEIGHT = 320, 180
NFRAMES = 6
SHARPNESS = 0.15
FD_H = 0.05
FD_REL_TOL = 0.02
FD_ABS_TOL = 1e-7
ALPHA = 0.05
LAMBDA = 0.05


class CheckError(RuntimeError):
    pass


def fail(msg: str) -> None:
    raise CheckError(msg)


# ══════════════════════════════════════════════════════════════ CPU 小工具/判定
def fd5_center(lm2: float, lm1: float, lp1: float, lp2: float, h: float) -> float:
    """4 阶 5 点中心差分一阶导（O(h^4)）。"""
    return (-lp2 + 8.0 * lp1 - 8.0 * lm1 + lm2) / (12.0 * h)


def rel_err(analytic: float, fd: float) -> float:
    return abs(analytic - fd) / max(abs(fd), abs(analytic), 1e-12)


def fd_limit(fd: float) -> float:
    return FD_ABS_TOL + FD_REL_TOL * max(abs(fd), 1e-9)


def classify_fd(analytic: float, fd: float, tol: float = FD_REL_TOL,
                abs_tol: float = FD_ABS_TOL) -> tuple[bool, float, float]:
    """返回 (是否接受, abs_err, rel_err)。"""
    abs_err = abs(analytic - fd)
    limit = abs_tol + tol * max(abs(fd), abs(analytic), 1e-9)
    rel = abs_err / max(abs(fd), abs(analytic), 1e-12)
    return abs_err <= limit, abs_err, rel


def assert_fd_pass(name: str, analytic: float, fd: float) -> dict:
    ok, abs_err, rel = classify_fd(analytic, fd)
    if not ok:
        fail(f"{name}: 解析梯度 {analytic:.9g} 与 FD {fd:.9g} 超容差 "
             f"(abs={abs_err:.3g}, rel={rel:.3g})")
    return {"name": name, "analytic": analytic, "fd": fd, "abs_err": abs_err,
            "rel_err": rel, "limit": fd_limit(fd), "pass": True}


def assert_fd_reject(name: str, analytic: float, fd: float) -> dict:
    ok, abs_err, rel = classify_fd(analytic, fd)
    if ok:
        fail(f"{name}: 反锚未红——解析 {analytic:.9g} 与 FD {fd:.9g} 仍在容差内 "
             f"(abs={abs_err:.3g}, rel={rel:.3g})")
    return {"name": name, "analytic": analytic, "fd": fd, "abs_err": abs_err,
            "rel_err": rel, "limit": fd_limit(fd), "pass": True, "rejected": True}


# ══════════════════════════════════════════════════════════════ 数据合成
def gen_frame(t: int, w: int, h: int):
    """合成真实 moving 帧：高频纹理色 + 逐帧对比度变化（让错帧反锚不抵消）+ 真实 velocity。

    HF 幅度逐帧交替 [1.0,0.15,...]：相邻帧 sharpness 敏感度不同 ⟹ self/next-frame
    错挂 dgrad 不会近似抵消（否则 K=2 时两项几乎相等会把错帧反锚洗白）。
    """
    color: list[float] = []
    depth: list[float] = []
    vel: list[float] = []
    gt: list[float] = []
    ph = 0.35 * t
    hfg = [1.0, 0.15, 1.0, 0.15, 1.0, 0.15][t % 6]
    for y in range(h):
        for x in range(w):
            u = (x + 0.5) / w
            v = (y + 0.5) / h
            hf = ((x * 17 + y * 29) % 13) / 12.0 - 0.5
            hf2 = ((x * 31 + y * 11) % 7) / 6.0 - 0.5
            r = 0.42 + hfg * 0.22 * hf + 0.15 * math.sin(2 * math.pi * (3 * u + 2 * v + ph))
            g = 0.40 + hfg * 0.22 * hf2 + 0.15 * math.sin(2 * math.pi * (2 * u - 3 * v + 0.7 * ph))
            b = 0.38 + hfg * 0.20 * hf + 0.12 * math.cos(2 * math.pi * (4 * u + 1.5 * v - ph))
            color.extend((clamp01(r), clamp01(g), clamp01(b), 1.0))
            depth.append(0.25 + 0.35 * v + 0.12 * math.sin(2 * math.pi * (2 * u + 0.5 * ph)))
            vx = 1.2 + 0.6 * math.sin(2 * math.pi * (u + 0.25 * ph))
            vy = 0.4 + 0.4 * math.cos(2 * math.pi * (v - 0.2 * ph))
            vel.extend((vx, vy, 1.0, 0.0))
            gr = 0.45 + 0.32 * hfg * hf + 0.18 * math.sin(2 * math.pi * (4 * u + 2 * v + ph + 0.1))
            gg = 0.43 + 0.30 * hfg * hf2 + 0.16 * math.cos(2 * math.pi * (3 * u - 2 * v + 0.8 * ph))
            gb = 0.41 + 0.28 * hfg * hf + 0.15 * math.sin(2 * math.pi * (2 * u + 4 * v - 0.6 * ph))
            gt.extend((clamp01(gr), clamp01(gg), clamp01(gb), 1.0))
    return color, depth, vel, gt


def clamp01(x: float) -> float:
    return max(0.02, min(0.98, x))


def write_raw_dataset(root: Path, w: int, h: int, frames) -> None:
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    manifest_frames = []
    for t, (color, depth, vel, gt) in enumerate(frames):
        d = root / "frames" / f"{t:04d}"
        (d / "inputs").mkdir(parents=True)
        (d / "gt").mkdir(parents=True)
        (root / f"frames/{t:04d}/inputs/color.bin").write_bytes(
            base.pack_raw(w, h, "rgba16_sfloat", struct.pack(f"<{len(color)}e", *color)))
        (root / f"frames/{t:04d}/inputs/scene_hdr.bin").write_bytes(
            base.pack_raw(w, h, "rgba16_sfloat", struct.pack(f"<{len(color)}e", *color)))
        (root / f"frames/{t:04d}/inputs/depth.bin").write_bytes(
            base.pack_raw(w, h, "d32_sfloat", struct.pack(f"<{len(depth)}f", *depth)))
        (root / f"frames/{t:04d}/inputs/velocity.bin").write_bytes(
            base.pack_raw(w, h, "rgba16_sfloat", struct.pack(f"<{len(vel)}e", *vel)))
        (root / f"frames/{t:04d}/gt/gt_scene_hdr.bin").write_bytes(
            base.pack_raw(w, h, "rgba32_sfloat", struct.pack(f"<{len(gt)}f", *gt)))
        manifest_frames.append({
            "idx": t,
            "inputs": {
                "color": {"file": f"frames/{t:04d}/inputs/color.bin",
                          "format": "rgba16_sfloat", "width": w, "height": h},
                "scene_hdr": {"file": f"frames/{t:04d}/inputs/scene_hdr.bin",
                              "format": "rgba16_sfloat", "width": w, "height": h},
                "depth": {"file": f"frames/{t:04d}/inputs/depth.bin",
                          "format": "d32_sfloat", "width": w, "height": h},
                "velocity": {"file": f"frames/{t:04d}/inputs/velocity.bin",
                             "format": "rgba16_sfloat", "width": w, "height": h},
            },
            "gt": {"file": f"frames/{t:04d}/gt/gt_scene_hdr.bin",
                   "format": "rgba32_sfloat", "width": w, "height": h},
        })
    (root / "manifest.json").write_text(json.dumps(
        {"schema": "gt-dynamic-seq-v1", "frames": manifest_frames}, indent=2), encoding="utf-8")


def scale_gt_dataset(src: Path, dst: Path, out_dump: Path, alpha: float, n: int) -> None:
    """GT = out_dump + alpha * (gt_base - out_dump)（不动输入/速度 ⟹ 前向输出不变）。"""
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


# ══════════════════════════════════════════════════════════════ 执行器编排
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


def run_tool(tag: str, dataset: Path | None, *, window: int, burnin: int,
             sharpness: float, ablate: str = "none", fixed: Path | None = None,
             verify: bool = True, diagnostics: bool = False,
             dump_dir: Path | None = None, lam: float = LAMBDA,
             memory_probe: str | None = None) -> dict:
    RUNS.mkdir(parents=True, exist_ok=True)
    LOGS.mkdir(parents=True, exist_ok=True)
    out_json = RUNS / f"{tag}.json"
    cmd = [str(TOOL), "--tbptt"]
    if memory_probe is not None:
        cmd += ["--memory-probe", memory_probe]
    else:
        cmd += ["--dataset", str(dataset)]
    cmd += ["--window", str(window), "--burnin", str(burnin),
            "--lambda", repr(lam), "--sharpness", repr(sharpness),
            "--shader-dir", str(SHADER_DIR), "--seed-spv", str(SEED_SPV),
            "--ablate", ablate, "--out", str(out_json)]
    if fixed is not None:
        cmd += ["--fixed-prev-out", str(fixed)]
    if verify:
        cmd += ["--verify-replay"]
    if diagnostics:
        cmd += ["--diagnostics"]
    if dump_dir is not None:
        if dump_dir.exists():
            shutil.rmtree(dump_dir)
        dump_dir.mkdir(parents=True)
        cmd += ["--dump-dir", str(dump_dir)]
    log_path = LOGS / f"{tag}.log"
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    log_path.write_text("$ " + " ".join(cmd) + "\n" + (p.stdout or "")
                        + (p.stderr or "") + f"\nrc={p.returncode}\n", encoding="utf-8")
    if p.returncode != 0:
        fail(f"{tag}: 执行器 rc={p.returncode}（见 {log_path}）")
    if not out_json.is_file():
        fail(f"{tag}: 未写 {out_json}")
    d = json.loads(out_json.read_text(encoding="utf-8"))
    if memory_probe is None:
        vvl = d.get("vvl", {})
        if vvl.get("errors", 1) != 0:
            fail(f"{tag}: VVL errors={vvl.get('errors')}（见 {log_path}）")
    d["_json"] = str(out_json)
    d["_log"] = str(log_path)
    return d


def grad_sharp(d: dict) -> float:
    return float(d["semantic"]["sharpness"])


def fd_runs(tag_prefix: str, dataset: Path, *, window: int, burnin: int,
            fixed: Path | None = None, lam: float = LAMBDA,
            verify: bool = True) -> dict:
    pts = [SHARPNESS - 2 * FD_H, SHARPNESS - FD_H, SHARPNESS,
           SHARPNESS + FD_H, SHARPNESS + 2 * FD_H]
    runs = {}
    losses = []
    for i, s in enumerate(pts):
        d = run_tool(f"{tag_prefix}_fd{i}", dataset, window=window, burnin=burnin,
                     sharpness=s, fixed=fixed, verify=verify, lam=lam)
        runs[f"{s:.6g}"] = d
        losses.append(float(d["loss_window"]))
    fd = fd5_center(losses[0], losses[1], losses[3], losses[4], FD_H)
    center = runs[f"{SHARPNESS:.6g}"]
    return {"points": pts, "losses": losses, "fd5": fd, "center": center,
            "analytic": grad_sharp(center), "runs": runs}


# ══════════════════════════════════════════════════════════════ 真 GPU 主体
def real_run() -> int:
    if not TOOL.is_file():
        fail(f"缺执行器 {TOOL}（先 cmake --build build --target fsr_own_oracle）")
    OUT.mkdir(parents=True, exist_ok=True)
    LOGS.mkdir(parents=True, exist_ok=True)
    (OUT / "runs").mkdir(exist_ok=True)
    seed_info = compile_seed_shader()

    # 1) 基础序列 + 真实前向 dump → 生成 α 缩放 GT 与 identity 数据集
    base_frames = [gen_frame(t, WIDTH, HEIGHT) for t in range(NFRAMES)]
    base_ds = DATASETS / "base_seq"
    write_raw_dataset(base_ds, WIDTH, HEIGHT, base_frames)
    base_dump = OUT / "base_forward_dump"
    dump_run = run_tool("base_forward_dump", base_ds, window=NFRAMES, burnin=0,
                        sharpness=SHARPNESS, lam=0.0, verify=False, dump_dir=base_dump)
    ds = DATASETS / "seq_alpha005"
    scale_gt_dataset(base_ds, ds, base_dump, ALPHA, NFRAMES)
    ds_id = DATASETS / "seq_identity"
    scale_gt_dataset(base_ds, ds_id, base_dump, 0.0, NFRAMES)

    readings: dict = {
        "schema": "training-tbptt-fixture-v1",
        "seed_shader": seed_info,
        "dataset": {"width": WIDTH, "height": HEIGHT,
                    "render_scale": 1.0, "frames": NFRAMES,
                    "alpha": ALPHA, "lambda": LAMBDA,
                    "sharpness_center": SHARPNESS, "fd_h": FD_H,
                    "fd_rel_tol": FD_REL_TOL,
                    "note": "GT = out_base + alpha*(gt_base-out_base)；GT residual 高频/逐帧变"},
        "checks": {},
        "evidence_logs": [dump_run["_log"]],
    }

    # 2) identity 正锚：GT≡out ⟹ loss/grads 精确 0
    id_checks = []
    for k, burn in ((2, 0), (2, 1)):
        d = run_tool(f"identity_k{k}_b{burn}", ds_id, window=k, burnin=burn,
                     sharpness=SHARPNESS, verify=True, diagnostics=True)
        if abs(float(d["loss_window"])) > 1e-12:
            fail(f"identity K={k} B={burn}: loss_window={d['loss_window']} ≠ 0")
        if max(abs(float(g)) for g in d["grads_sum"]) > 1e-12:
            fail(f"identity K={k} B={burn}: grads 非 0: {d['grads_sum']}")
        if not all(f["replay_match"] for f in d["frames"]):
            fail(f"identity K={k} B={burn}: replay 未逐位一致")
        id_checks.append({"window": k, "burnin": burn,
                          "loss_window": d["loss_window"],
                          "grads_max_abs": max(abs(float(g)) for g in d["grads_sum"]),
                          "replay": [f["replay_match"] for f in d["frames"]],
                          "log": d["_log"]})
        readings["evidence_logs"].append(d["_log"])
    readings["checks"]["identity"] = id_checks

    # 3) K=2 burnin=0：FD 正锚 + K=1 detach 反锚 + 错帧/符号反锚
    fd_k2 = fd_runs("k2b0", ds, window=2, burnin=0)
    k2_pass = assert_fd_pass("K=2 burnin=0 解析 vs raw FD5", fd_k2["analytic"],
                             fd_k2["fd5"])
    nd = run_tool("k2b0_no_dgrad", ds, window=2, burnin=0, sharpness=SHARPNESS,
                  ablate="no-dgrad", verify=True)
    k2_nd = assert_fd_reject("K=1 detach(no-dgrad) 冒充 K=2", grad_sharp(nd),
                             fd_k2["fd5"])
    cross_delta = fd_k2["analytic"] - grad_sharp(nd)
    if abs(cross_delta) <= FD_REL_TOL * abs(fd_k2["fd5"]):
        fail("K=2 解析与 K=1 detach 解析差不够显著（无法证明 prev_out 跨帧边贡献）")
    k2_ab = {}
    for ab in ("sign-flip", "self-frame", "next-frame", "half-dloss"):
        d = run_tool(f"k2b0_{ab}", ds, window=2, burnin=0, sharpness=SHARPNESS,
                     ablate=ab, verify=True)
        k2_ab[ab] = assert_fd_reject(f"K=2 burnin=0 {ab}", grad_sharp(d),
                                     fd_k2["fd5"])
    k1_win = run_tool("k1b0_base", ds, window=1, burnin=0, sharpness=SHARPNESS,
                      verify=True)
    readings["checks"]["k2_burnin0"] = {
        "fd": {"points": fd_k2["points"], "losses": fd_k2["losses"],
               "fd5": fd_k2["fd5"], "analytic_k2": fd_k2["analytic"],
               "pass": k2_pass},
        "k1_detach": {**k2_nd, "analytic_k1": grad_sharp(nd),
                      "cross_delta": cross_delta,
                      "cross_fraction": abs(cross_delta) / max(abs(fd_k2["analytic"]), 1e-30),
                      "log": nd["_log"]},
        "k1_window1_grad": grad_sharp(k1_win),
        "ablations": k2_ab,
        "replay": [f["replay_match"] for f in fd_k2["center"]["frames"]],
    }
    readings["evidence_logs"] += [nd["_log"], fd_k2["center"]["_log"]]

    # 4) burn-in=1 与窗口边界 detach
    b1_dump = OUT / "burn1_base_dump"
    b1_base = run_tool("k2b1_base", ds, window=2, burnin=1, sharpness=SHARPNESS,
                       verify=True, diagnostics=True, dump_dir=b1_dump)
    if not all(f["replay_match"] for f in b1_base["frames"]):
        fail("burn-in=1 baseline: replay 未逐位一致")
    if not b1_base["frames"][0]["temporal_active"]:
        fail("burn-in=1: 窗口首帧 temporal_active 应为 true")
    if b1_base["frames"][0]["dgrad_abs_sum"] <= 0.0:
        fail("burn-in=1: 窗口首帧 prev_out dgrad 非零但应被窗口边界 detach 丢弃")
    fixed = b1_dump / "burnin_out_0.bin"
    if not fixed.is_file():
        fail(f"burn-in=1 未 dump {fixed}")
    b1_fixed = run_tool("k2b1_base_fixed", ds, window=2, burnin=1,
                        sharpness=SHARPNESS, fixed=fixed, verify=True)
    if abs(float(b1_fixed["loss_window"]) - float(b1_base["loss_window"])) > 1e-12 \
       or abs(grad_sharp(b1_fixed) - grad_sharp(b1_base)) > 1e-12:
        fail("fixed-prev-out(基线同值) 改动了 loss/梯度")
    fd_b1_fixed = fd_runs("k2b1_frozen", ds, window=2, burnin=1, fixed=fixed)
    b1_pass = assert_fd_pass("K=2 burnin=1 边界冻结 FD 正锚",
                             fd_b1_fixed["analytic"], fd_b1_fixed["fd5"])
    fd_b1_full = fd_runs("k2b1_full", ds, window=2, burnin=1)
    b1_full_reject = assert_fd_reject(
        "burn-in=1 未冻结边界(full FD) vs detach 解析",
        fd_b1_fixed["analytic"], fd_b1_full["fd5"])
    leak = run_tool("k2b1_leak", ds, window=2, burnin=1, sharpness=SHARPNESS,
                    ablate="leak-prewindow", fixed=fixed, verify=True)
    leak_rej = assert_fd_reject("leak-prewindow 反锚 vs frozen FD",
                                grad_sharp(leak), fd_b1_fixed["fd5"])
    leak_match = assert_fd_pass("leak-prewindow vs full FD（机制证明）",
                                grad_sharp(leak), fd_b1_full["fd5"])
    b1_abl = {}
    for ab in ("no-dgrad", "sign-flip", "self-frame", "next-frame"):
        d = run_tool(f"k2b1_{ab}", ds, window=2, burnin=1, sharpness=SHARPNESS,
                     ablate=ab, fixed=fixed, verify=True)
        b1_abl[ab] = assert_fd_reject(f"K=2 burnin=1 {ab}", grad_sharp(d),
                                      fd_b1_fixed["fd5"])
    wrong = run_tool("k2b1_wrong_state_slot", ds, window=2, burnin=1,
                     sharpness=SHARPNESS, ablate="wrong-state-slot", fixed=fixed,
                     verify=True)
    if all(f["replay_match"] for f in wrong["frames"]):
        fail("wrong-state-slot 反锚未红（replay 仍逐位一致）")
    wrong_reject = assert_fd_reject("wrong-state-slot vs frozen FD",
                                    grad_sharp(wrong), fd_b1_fixed["fd5"])
    norestore = run_tool("k2b1_no_restore", ds, window=2, burnin=1,
                         sharpness=SHARPNESS, ablate="no-restore", fixed=fixed,
                         verify=True)
    if all(f["replay_match"] for f in norestore["frames"]):
        fail("no-restore 反锚未红（replay 仍逐位一致）")
    readings["checks"]["burnin1_boundary_detach"] = {
        "base": {"loss_window": b1_base["loss_window"],
                 "analytic": grad_sharp(b1_base),
                 "dgrad_abs_sum_frame0": b1_base["frames"][0]["dgrad_abs_sum"],
                 "dgrad_abs_sum_frame1": b1_base["frames"][1]["dgrad_abs_sum"],
                 "replay": [f["replay_match"] for f in b1_base["frames"]],
                 "log": b1_base["_log"]},
        "fd_frozen": {"points": fd_b1_fixed["points"],
                      "losses": fd_b1_fixed["losses"],
                      "fd5": fd_b1_fixed["fd5"], "pass": b1_pass},
        "fd_full": {"fd5": fd_b1_full["fd5"],
                    "base_vs_full_rejected": b1_full_reject},
        "leak_prewindow": {"analytic": grad_sharp(leak),
                           "vs_frozen_rejected": leak_rej,
                           "vs_full_pass": leak_match, "log": leak["_log"]},
        "ablations": b1_abl,
        "state_cache_mutations": {
            "wrong_state_slot": {"analytic": grad_sharp(wrong),
                                 "replay": [f["replay_match"] for f in wrong["frames"]],
                                 "fd_rejected": wrong_reject, "log": wrong["_log"]},
            "no_restore": {"analytic": grad_sharp(norestore),
                           "replay": [f["replay_match"] for f in norestore["frames"]],
                           "log": norestore["_log"]},
        },
    }
    readings["evidence_logs"] += [b1_base["_log"], leak["_log"], wrong["_log"],
                                  norestore["_log"]]

    # 5) K=4：同 harness FD 正锚 + 反锚（burnin=0），K=4 burnin=1 边界冻结 FD
    fd_k4 = fd_runs("k4b0", ds, window=4, burnin=0)
    k4_pass = assert_fd_pass("K=4 burnin=0 解析 vs raw FD5", fd_k4["analytic"],
                             fd_k4["fd5"])
    k4_abl = {}
    for ab in ("no-dgrad", "sign-flip", "self-frame", "next-frame"):
        d = run_tool(f"k4b0_{ab}", ds, window=4, burnin=0, sharpness=SHARPNESS,
                     ablate=ab, verify=True)
        k4_abl[ab] = assert_fd_reject(f"K=4 burnin=0 {ab}", grad_sharp(d),
                                      fd_k4["fd5"])
    k4_nr = run_tool("k4b0_no_restore", ds, window=4, burnin=0, sharpness=SHARPNESS,
                     ablate="no-restore", verify=True)
    if all(f["replay_match"] for f in k4_nr["frames"]):
        fail("K=4 no-restore 反锚未红（replay 仍逐位一致）")
    fd_k4b1 = fd_runs("k4b1_frozen", ds, window=4, burnin=1, fixed=fixed)
    k4b1_pass = assert_fd_pass("K=4 burnin=1 边界冻结 FD 正锚",
                               fd_k4b1["analytic"], fd_k4b1["fd5"])
    readings["checks"]["k4"] = {
        "burnin0": {"fd5": fd_k4["fd5"], "analytic": fd_k4["analytic"],
                    "pass": k4_pass, "ablations": k4_abl,
                    "replay": [f["replay_match"] for f in fd_k4["center"]["frames"]],
                    "no_restore_replay": [f["replay_match"] for f in k4_nr["frames"]],
                    "log": fd_k4["center"]["_log"]},
        "burnin1_frozen": {"fd5": fd_k4b1["fd5"], "analytic": fd_k4b1["analytic"],
                           "pass": k4b1_pass, "log": fd_k4b1["center"]["_log"]},
    }
    readings["evidence_logs"] += [fd_k4["center"]["_log"], k4_nr["_log"],
                                  fd_k4b1["center"]["_log"]]

    # 6) 确定性与 dump 逐字节：同配置两跑独立进程
    det1 = OUT / "det1_dump"
    det2 = OUT / "det2_dump"
    r1 = run_tool("det_run1", ds, window=2, burnin=0, sharpness=SHARPNESS,
                  verify=True, diagnostics=True, dump_dir=det1)
    r2 = run_tool("det_run2", ds, window=2, burnin=0, sharpness=SHARPNESS,
                  verify=True, diagnostics=True, dump_dir=det2)
    if r1["result_sha"] != r2["result_sha"]:
        fail("两跑 result_sha 不一致（非确定性）")
    if r1["loss_window"] != r2["loss_window"] or r1["grads_sum"] != r2["grads_sum"]:
        fail("两跑 loss/grads 非逐位一致")
    files1 = sorted(p.name for p in det1.iterdir() if p.is_file())
    files2 = sorted(p.name for p in det2.iterdir() if p.is_file())
    if files1 != files2:
        fail("两跑 dump 文件集合不一致")
    dump_sha = {}
    for name in files1:
        h1 = hashlib.sha256((det1 / name).read_bytes()).hexdigest()
        h2 = hashlib.sha256((det2 / name).read_bytes()).hexdigest()
        if h1 != h2:
            fail(f"两跑 dump 文件 {name} 字节不一致")
        dump_sha[name] = h1
    readings["checks"]["determinism"] = {
        "result_sha": r1["result_sha"],
        "loss_window": r1["loss_window"],
        "grads_sum": r1["grads_sum"],
        "dump_files": len(files1),
        "dump_sha_match": True,
        "dump_shas": dump_sha,
        "logs": [r1["_log"], r2["_log"]],
    }

    # 7) 显存读数：640×360 / 1280×720，K=2/4（实建 Vulkan 资源按 allocationSize 求和）
    mem = {}
    for res, (w, h) in (("640x360", (640, 360)), ("1280x720", (1280, 720))):
        for k in (2, 4):
            tag = f"mem_{res}_k{k}"
            d = run_tool(tag, None, window=k, burnin=0, sharpness=SHARPNESS,
                         verify=False, memory_probe=f"{w}x{h}")
            m = d["memory"]
            for key in ("perFrameCacheBytes", "windowCacheBytes",
                        "totalAllocatedBytes", "stateSlotsTotalBytes",
                        "outSlotsTotalBytes", "trainingImagesBytes",
                        "trainingBuffersBytes", "forwardImagesBytes"):
                if m.get(key, 0) <= 0:
                    fail(f"{tag}: memory 字段 {key} 非正: {m.get(key)}")
            if m["stateSlotCountPerFrame"] != 9:
                fail(f"{tag}: stateSlotCountPerFrame != 9")
            mem[f"{res}_k{k}"] = {"memory": m, "log": d["_log"]}
            readings["evidence_logs"].append(d["_log"])
    readings["checks"]["memory"] = mem

    # 8) 关键汇总（人读）
    readings["summary"] = {
        "k2_burnin0": {"analytic": fd_k2["analytic"], "fd5": fd_k2["fd5"],
                       "rel": k2_pass["rel_err"],
                       "k1_detach_analytic": grad_sharp(nd),
                       "k1_rel_rejected": k2_nd["rel_err"],
                       "cross_fraction": abs(cross_delta) / max(abs(fd_k2["analytic"]), 1e-30)},
        "k2_burnin1_frozen": {"analytic": fd_b1_fixed["analytic"],
                              "fd5": fd_b1_fixed["fd5"],
                              "rel": b1_pass["rel_err"],
                              "full_fd5": fd_b1_full["fd5"],
                              "leak_analytic": grad_sharp(leak),
                              "leak_rel_vs_full": leak_match["rel_err"]},
        "k4_burnin0": {"analytic": fd_k4["analytic"], "fd5": fd_k4["fd5"],
                       "rel": k4_pass["rel_err"]},
        "k4_burnin1_frozen": {"analytic": fd_k4b1["analytic"],
                              "fd5": fd_k4b1["fd5"],
                              "rel": k4b1_pass["rel_err"]},
        "determinism_sha": r1["result_sha"],
        "memory": {k: {"perFrameCacheBytes": v["memory"]["perFrameCacheBytes"],
                       "windowCacheBytes": v["memory"]["windowCacheBytes"],
                       "perFrameCacheMiB": round(v["memory"]["perFrameCacheBytes"] / (1 << 20), 3),
                       "windowCacheMiB": round(v["memory"]["windowCacheBytes"] / (1 << 20), 3),
                       "totalAllocatedMiB": round(v["memory"]["totalAllocatedBytes"] / (1 << 20), 3)}
                   for k, v in mem.items()},
    }
    (OUT / "readings.json").write_text(json.dumps(readings, indent=2, ensure_ascii=False),
                                       encoding="utf-8")
    print(f"[training_tbptt_check] K=2 B=0 解析={fd_k2['analytic']:.6e} "
          f"FD5={fd_k2['fd5']:.6e} rel={k2_pass['rel_err']:.3%} "
          f"K1(no-dgrad) rel={k2_nd['rel_err']:.3%} cross={abs(cross_delta)/max(abs(fd_k2['analytic']),1e-30):.2%}")
    print(f"[training_tbptt_check] K=2 B=1 frozen 解析={fd_b1_fixed['analytic']:.6e} "
          f"FD5={fd_b1_fixed['fd5']:.6e} rel={b1_pass['rel_err']:.3%} "
          f"fullFD={fd_b1_full['fd5']:.6e} leak={grad_sharp(leak):.6e}")
    print(f"[training_tbptt_check] K=4 B=0 rel={k4_pass['rel_err']:.3%}; "
          f"K=4 B=1 frozen rel={k4b1_pass['rel_err']:.3%}")
    print(f"[training_tbptt_check] determinism sha={r1['result_sha'][:16]} "
          f"dumps={len(files1)} 逐字节一致")
    for k, v in readings["summary"]["memory"].items():
        print(f"[training_tbptt_check] 内存 {k}: perFrame={v['perFrameCacheMiB']} MiB "
              f"windowCache={v['windowCacheMiB']} MiB total={v['totalAllocatedMiB']} MiB")
    print(f"[training_tbptt_check] PASS（readings={OUT/'readings.json'}）")
    return 0


# ══════════════════════════════════════════════════════════════ CPU selftest
def selftest() -> int:
    tests = 0

    # 1. 5 点 FD 对 ≤4 次多项式精确
    def poly(x):
        return 2.0 + 3.0 * x - 0.5 * x * x + 0.25 * x ** 3 + 0.1 * x ** 4

    def dpoly(x):
        return 3.0 - x + 0.75 * x * x + 0.4 * x ** 3
    for c in (-0.3, 0.15, 0.8):
        for h in (1e-2, 0.05):
            fd = fd5_center(poly(c - 2 * h), poly(c - h), poly(c + h), poly(c + 2 * h), h)
            if abs(fd - dpoly(c)) > 1e-9:
                fail(f"selftest fd5 多项式不精确 c={c} h={h}: {fd} vs {dpoly(c)}")
            tests += 1

    # 2. FD 判定正反锚分类
    ok, _, _ = classify_fd(-2.0e-4, -2.01e-4)
    if not ok:
        fail("selftest: 1% 偏差应接受")
    ok, _, _ = classify_fd(-2.0e-4, -2.6e-4)
    if ok:
        fail("selftest: 30% 偏差应拒绝（反锚逻辑失效）")
    tests += 2

    # 3. KDXRAW01 编码/头字段往返（只用 stdlib 解头）
    payload = struct.pack("<3f", 1.0, -2.0, 0.5)
    raw = base.pack_raw(1, 1, "rgba32_sfloat", payload)
    magic, w, h, bpp, tag_len, tag_raw, plen, res = struct.unpack_from(
        "<8sIIII24sQQ", raw, 0)
    if (magic, w, h, bpp, tag_len, plen, res) != (b"KDXRAW01", 1, 1, 16, 13,
                                                  len(payload), 0):
        fail("selftest: KDXRAW01 头往返不符")
    if struct.unpack("<3f", raw[64:]) != (1.0, -2.0, 0.5):
        fail("selftest: KDXRAW01 载荷不符")
    tests += 1

    # 4. identity 零判据 / 跨帧差分类
    if abs(0.0) > 1e-12 or max(abs(g) for g in [0.0] * 12) > 1e-12:
        fail("selftest: 零判据自矛盾")
    k2, k1, fd = -3.0e-4, -2.4e-4, -3.0e-4
    if abs(k2 - k1) <= FD_REL_TOL * abs(fd):
        fail("selftest: 跨帧差分类逻辑失效")
    tests += 1

    # 5. 合成器确定性（同参数两次调用逐值相同）与 clamp 区间
    a = gen_frame(1, 32, 18)
    b = gen_frame(1, 32, 18)
    if a != b:
        fail("selftest: gen_frame 非确定性")
    if not all(0.0 <= v <= 1.0 for v in a[0][::4] + a[3][::4]):
        fail("selftest: color/gt 越出 [0,1]")
    tests += 1

    print(f"[training_tbptt_check] --selftest PASS（{tests} 组正反锚）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true", help="纯 CPU 自检，毫秒级")
    args = ap.parse_args()
    try:
        return selftest() if args.selftest else real_run()
    except CheckError as exc:
        print(f"\033[1;31m[training_tbptt_check] FAIL:\033[0m {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
