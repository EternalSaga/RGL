#!/usr/bin/env python3
"""动态配对序列生成与校验（dev-only，阶段 1B）。

口径（docs/上采样可微训练_规范.md §3.1 / §3.9 / 阶段 1B）：
  · 每个训练帧的 LR 输入与 GT 必须是**同一状态 S(t)**（相机位姿 / 物体 / 动画 / 灯一致）；
  · LR 输入 = 上采样实际消费的输入面：`ao_applied`（FSR 色输入链头，线性 HDR pre-upscale）、
    `depth`（主深度 D32）、`velocity`（基空间 un-jittered 速度，rgba16 `.xy` = prev−cur 像素，
    `.z` 有效位）、jitter 相位/偏移、exposure、固定 frameTimeDelta；
  · GT = 同一状态 N 帧子像素 jitter 的**线性 HDR 逐像素均值**（`aa=off` +
    `taa.jitter_only_period` + 参考 RTGI profile `state_only_k4`）；
  · warmup 帧 W（8–16）与训练窗口 T 连续录制；固定 step/dt（`sim.mode=deterministic`），
    不读墙钟（FSR `frameTimeDelta` 由 dev-only `fsr.fixed_frame_time_ms` 定值）。

## 方案（最小改动，基于 1B 小实验结果）

选中「**双进程按状态轨迹对齐 + 冻结状态逐帧抓 jitter 样本**」（计划候选 ②×③）：

  1. **LR 进程**：`aa=fsr` 交付推理图 + deterministic（1 渲染帧 = 1 步）+ 定值
     `fsr.fixed_frame_time_ms`，用一次 `/readback frames=W+T start_frame=F` 连拍
     warmup+window 的连续帧（相机 `camera.lua frame_yaw/frame_dolly` 按帧号纯函数推进，
     `animation.frame_driven` / `motion=` RigidMotion / `spin_frame_angle` 按 stepIndex 推进）。
  2. **GT 进程**：同场景/运动/相机配置但 `aa=off` + `taa.jitter_only_period=P` +
     `rtgi=<state_only_k4>`。启动后 `/sim/control {"paused":true}` 暂停，再按 LR manifest 给出的
     stepIndex 逐个 `/sim/control {"step":n}` 推进到 S(t)；到点后状态冻结（stepIndex 不动、
     帧驱动相机在暂停 0 步帧也不推进——见 `cameraSystem(..., stepsThisFrame)` 重载），
     连拍 N 帧（frameId 前进 ⟹ jitter 相位换、状态不变），逐像素浮点均值 = GT(t)。
  3. 每帧核对 LR/GT 的 `stateHash`（stepIndex + simHash + 相机位姿 + 曝光 + near/far，
     不含 jitter 相位），不一致直接 fail-fast。

## 为什么不用 camera.lua 帧驱动在 GT 侧直接跑

`frame_yaw/frame_dolly` 的计数器是「渲染帧」而非 stepIndex；GT 侧同一状态要连拍 N 帧
抖动样本，若计数器随渲染帧走则相机每张都动 = 同状态不成立。本次在 `cameraSystem` 增加
带 `stepsThisFrame` 的重载：**仅**在 `SimControl.paused && stepsThisFrame==0` 时冻结帧驱动相机
（暂停本来承诺「相机 WASD、动画、灯全停」），不暂停路径（含 deterministic 1 步/帧）
逐位不变、默认 `frame_yaw=frame_dolly=0` 路径更是零算术。于是两进程在相同 stepIndex 上
自然得到同一相机姿态（`yawFrameIndex == stepIndex`），无需 RPC 回写机位。

## 产物（默认 `build/gt_dataset/<name>/`，不入 git）

  manifest.json       schema=gt-dynamic-seq-v1：场景/运动/seed、warmup/window、tick/dt、
                      render/upscale 分辨率、render_scale、jitter 序列、RTGI profile（请求+日志
                      回声+图形态）、每帧输入/GT 文件路径+sha256、stateHash、相机位姿、图事实、
                      引擎信息
  frames/<idx>/inputs/{color,scene_hdr,depth,velocity}.bin   KDXRAW01 原始浮点
  frames/<idx>/gt/gt_scene_hdr.bin                           KDXRAW01 rgba32_sfloat 均值
  capture_manifests/  引擎原始 /readback manifest 副本（逐帧审计用）
  engine_lr.log / engine_gt.log  引擎 stdout+stderr（error 行计入 fail-fast）
  README.md           格式与校验说明

## 子命令

  generate  起 LR/GT 两个引擎进程采集并落盘序列（`--preset` 或逐项覆盖）
  validate  校验现有序列（缺帧/错尺寸/非有限/帧不连续/状态不一致/错配对/关抖动/混时域等
            fail-fast）
  selftest  离线正反锚（合成小序列合法通过；每类坏序列必须被 validate 点名拒绝）

复用：`tools/gt_static_ref.py` 的 RTGI profile 校验/图形态闸/KDXRAW01 解析、`tools/smoke.py`
的 staging patch_lua、`tools/regress.py` 的 RPC 调用。
"""
from __future__ import annotations

import argparse
import array
import hashlib
import json
import math
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_KDX = ROOT / "build" / "kdx"
EXE_NAME = "kdx"
IMGQA_BIN = ROOT / "build" / "tools" / "imgqa" / "imgqa"
STAGING_ROOT = BUILD_KDX / ".gt_dyn_staging"
sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402
import regress  # noqa: E402
import gt_static_ref as gts  # noqa: E402

SCHEMA = "gt-dynamic-seq-v1"
GT_RTGI_PROFILE = "state_only_k4"
INPUT_NAMES = ("color", "scene_hdr", "depth", "velocity")
# 文件内的附件名 → 最终 inputs 文件名（color = FSR 实际消费的链头 ao_applied）
INPUT_ATTACHMENTS = {
    "ao_applied": ("color", "rgba16_sfloat"),
    "scene_hdr": ("scene_hdr", "rgba16_sfloat"),
    "depth": ("depth", "d32_sfloat"),
    "velocity": ("velocity", "rgba16_sfloat"),
}

# 预设：配置（场景/运动源）入库；数据落在 build/gt_dataset/<name>/（不入 git）。
PRESETS: dict[str, dict[str, object]] = {
    "bistro_static": {
        "description": "Bistro 外景静态机位（无相机/物体运动；状态步号仍逐帧推进）",
        "scene_profile": "bistro_exterior",
        "camera": {},
        "scene": {},
        "animation": {},
        "expect": "static",
    },
    "bistro_camera": {
        "description": "Bistro 外景相机帧驱动 yaw（camera.lua frame_yaw，0.2°/帧，纯函数）",
        "scene_profile": "bistro_exterior",
        "camera": {"frame_yaw": "0.00349066"},
        "scene": {},
        "animation": {},
        "expect": "camera",
    },
    "bistro_camera_dolly": {
        "description": "Bistro 外景相机帧驱动往返推拉（frame_dolly_amplitude/period）",
        "scene_profile": "bistro_exterior",
        "camera": {"frame_dolly_amplitude": "0.35", "frame_dolly_period": "16.0"},
        "scene": {},
        "animation": {},
        "expect": "camera",
    },
    "fox_object": {
        "description": "程序化球体 RigidMotion 物体运动（stepIndex 纯函数，+0.125 m/帧）+ Fox 场景光照",
        "scene_profile": "velocity_rigid_up",
        # 球 base y=-3、+0.125 m/step：step 48..59 → y=3.0..4.375（全程在画面内；
        # 到 step 64..75 会升到 y=5..6.375 接近/越出画幅 ⟹ 本预设钉 start_frame=48）。
        "start_frame": 48,
        "camera": {},
        "scene": {},
        "animation": {},
        "expect": "object",
    },
    "fox_skeletal": {
        "description": "Khronos Fox 骨骼动画（animation.frame_driven，stepIndex 纯函数）",
        "scene_profile": "anim_fox",
        "camera": {},
        "scene": {},
        "animation": {
            "enabled": "true",
            "frame_driven": "true",
            "clip": "\"Walk\"",
            "frame_seconds": "0.05",
        },
        "runtime": {"rtgi.dynamic_tlas": "true"},
        "expect": "object",
    },
}


# 与 gt_static_ref 共用同一异常类：复用它的图形态/RTGI/容器判据时，上层统一 catch 一处。
GtError = gts.GtError


# ── 状态哈希与图事实（gen / validate / selftest 共用一份）──────────────────────
def state_payload(man: dict) -> dict:
    """从引擎逐帧 manifest 抽「场景状态」字段（不含 jitter 相位 / 渲染分辨率相关矩阵）。

    状态 = stepIndex + simHash + 相机位姿 + 曝光 + 投影实际 near/far；`simHash` 已覆盖
    物体变换/灯/自旋/动画相位（见 kdx/base/sim/sim_hash.cppm），相机位姿与曝光补它明确不含的
    两部分。jitter 是采样相位不是状态，故排除。
    """
    cam = man.get("camera")
    if not isinstance(cam, dict):
        raise GtError("manifest 缺 camera 对象")
    vp = man.get("viewProjection")
    if not isinstance(vp, dict):
        raise GtError("manifest 缺 viewProjection（1B 新字段；引擎版本太旧？）")
    return {
        "stepIndex": int(man.get("stepIndex", -1)),
        "simHash": str(man.get("simHash", "")),
        "camera": {
            "mode": cam.get("mode"),
            "position": cam.get("position"),
            "target": cam.get("target"),
            "up": cam.get("up"),
            "yawDegrees": cam.get("yawDegrees"),
            "pitchDegrees": cam.get("pitchDegrees"),
            "fovDegrees": cam.get("fovDegrees"),
        },
        "exposure": man.get("exposure"),
        "near": vp.get("near"),
        "far": vp.get("far"),
    }


def state_hash(payload: dict) -> str:
    blob = json.dumps(payload, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(blob.encode("utf-8")).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def graph_facts(state: dict) -> dict:
    """把 `/state` 的图形态压成可比对/可落盘的快照（passes + 附件含 reserved 位 + fsr 段）。"""
    caps = state.get("capabilities", {})
    passes = [p.get("name") for p in caps.get("passes", []) if isinstance(p, dict)]
    atts = []
    for a in caps.get("attachments", []):
        if isinstance(a, dict):
            atts.append({"name": a.get("name"), "reserved": bool(a.get("reserved"))})
    fsr = state.get("fsr", {}) if isinstance(state.get("fsr"), dict) else {}
    return {
        "passes": [p for p in passes if isinstance(p, str)],
        "attachments": atts,
        "active_attachments": [a["name"] for a in atts if not a["reserved"]],
        "fsr": {
            "gateOpen": bool(fsr.get("gateOpen")),
            "usable": bool(fsr.get("usable")),
            "jitterWired": bool(fsr.get("jitterWired")),
            "jitterPhase": int(fsr.get("jitterPhase", 0)),
            "temporalEffective": bool(fsr.get("temporalEffective")),
        },
    }


def check_lr_graph(facts: dict) -> None:
    active = set(facts.get("active_attachments", []))
    passes = set(facts.get("passes", []))
    for name in ("ao_applied", "depth", "velocity", "scene_hdr"):
        if name not in active:
            raise GtError(f"LR 图缺少上采样输入附件 {name!r}（active={sorted(active)}）")
    if not {"upscale_prepare_inputs"} <= passes:
        raise GtError("LR 图里没有自家上采样 pass `upscale_prepare_inputs`（aa=fsr 没落图？）")
    bad = sorted(n for n in ("taa", "taa_commit") if n in passes)
    if bad:
        raise GtError(f"LR 图里混入了 TAA 时域 pass {bad}（aa 三态应互斥）")
    fsr = facts.get("fsr", {})
    if not (fsr.get("gateOpen") and fsr.get("usable") and fsr.get("jitterWired")):
        raise GtError(f"LR 图 FSR 未完整生效（gateOpen/usable/jitterWired 需全真）：{fsr}")
    if int(fsr.get("jitterPhase", 0)) <= 0:
        raise GtError(f"LR 图 FSR jitterPhase={fsr.get('jitterPhase')}（没有抖动序列）")


def check_gt_graph(facts: dict, rtgi_requested: dict) -> None:
    """GT 图形态：aa=off 无 TAA/FSR + RTGI 参考 profile 与 state_only_k4 逐项一致。"""
    fake = {
        "capabilities": {
            "passes": [{"name": n} for n in facts.get("passes", [])],
            "attachments": facts.get("attachments", []),
        },
        "fsr": {"gateOpen": bool(facts.get("fsr", {}).get("gateOpen"))},
    }
    gts.check_graph_not_temporal(fake, rtgi_requested)
    active = set(facts.get("active_attachments", []))
    if "ao_applied" in active or "velocity" in active:
        raise GtError("GT 参考图不应有 ao_applied/velocity（aa=off + 关去噪尾；混时域/推理件？）")


# ── 文件/浮点解码（复用 KDXRAW01；half 用 struct 'e' 快解）────────────────────
def scan_nonfinite_bits(payload: bytes, format_tag: str, path: Path) -> None:
    if format_tag in ("rgba16_sfloat", "rg16_sfloat", "r16_sfloat", "rg16_snorm",
                      "r16_snorm"):
        bits = array.array("H")
        bits.frombytes(payload)
        if sys.byteorder != "little":
            bits.byteswap()
        for i, h in enumerate(bits):
            if ((h >> 10) & 0x1F) == 0x1F:
                raise GtError(f"{path}: 非有限值（half 索引 {i}）——GT/输入不接受 NaN/Inf")
        return
    if format_tag in ("rgba32_sfloat", "d32_sfloat", "r32_sfloat", "rg32_sfloat"):
        vals = array.array("f")
        vals.frombytes(payload)
        if sys.byteorder != "little":
            vals.byteswap()
        for i, v in enumerate(vals):
            if not math.isfinite(v):
                raise GtError(f"{path}: 非有限值（float 索引 {i}）——GT/输入不接受 NaN/Inf")
        return
    if format_tag in ("rgba8_srgb", "rgba8_unorm", "r8_unorm"):
        return
    raise GtError(f"{path}: 未知格式 {format_tag!r}（非有限检查表不认识）")


def decode_half_payload(payload: bytes, path: Path, width: int, height: int) -> list[float]:
    """RGBA16F payload → float 列表（先扫非有限值，再零拷贝式 struct 解码）。"""
    scan_nonfinite_bits(payload, "rgba16_sfloat", path)
    n = width * height * 4
    if len(payload) != n * 2:
        raise GtError(f"{path}: rgba16_sfloat payload {len(payload)} != {n * 2}")
    if sys.byteorder == "little":
        return list(struct.unpack(f"<{n}e", payload))
    vals = array.array("H")
    vals.frombytes(payload)
    vals.byteswap()
    return list(struct.unpack(f"<{n}e", vals.tobytes()))


def decode_float_payload(payload: bytes, path: Path, bpp: int) -> list[float]:
    scan_nonfinite_bits(payload, "rgba32_sfloat" if bpp == 4 else "rgba32_sfloat", path) \
        if bpp == 4 else None
    if len(payload) % 4 != 0:
        raise GtError(f"{path}: float payload 长度 {len(payload)} 不是 4B 整数倍")
    vals = array.array("f")
    vals.frombytes(payload)
    if sys.byteorder != "little":
        vals.byteswap()
    for i, v in enumerate(vals):
        if not math.isfinite(v):
            raise GtError(f"{path}: 非有限值（float 索引 {i}）")
    return list(vals)


def read_attachment_bin(frame_dir: Path, manifest: dict, name: str) -> tuple[dict, bytes]:
    atts = manifest.get("attachments")
    if not isinstance(atts, list):
        raise GtError(f"{frame_dir}/manifest.json: 缺 attachments 数组")
    hit = [a for a in atts if isinstance(a, dict) and a.get("name") == name]
    if len(hit) != 1:
        raise GtError(f"{frame_dir}: manifest 里 {name} 条目数 {len(hit)}（须恰好 1）")
    entry = hit[0]
    path = frame_dir / entry["file"]
    if not path.is_file():
        raise GtError(f"缺附件文件：{path}")
    meta, payload = gts.parse_raw(path)
    if meta["formatTag"] != entry.get("format"):
        raise GtError(f"{path}: 容器格式 {meta['formatTag']} ≠ manifest {entry.get('format')}")
    if (meta["width"], meta["height"]) != (entry.get("width"), entry.get("height")):
        raise GtError(f"{path}: 容器尺寸 {meta['width']}x{meta['height']} ≠ manifest")
    return meta, payload


def mean_gt_frames(vals_list: list[list[float]], w: int, h: int) -> tuple[list[float], dict]:
    """N 帧 RGBA float 逐像素均值 + jitter 存在性读数（相邻帧 RGB mean|Δ|）。"""
    if not vals_list:
        raise GtError("没有 GT 样本帧")
    nfr = len(vals_list)
    n = len(vals_list[0])
    if n != w * h * 4:
        raise GtError(f"scene_hdr 元素数 {n} ≠ {w}*{h}*4")
    acc = list(vals_list[0])
    for vals in vals_list[1:]:
        if len(vals) != n:
            raise GtError("GT 样本帧尺寸不一致")
        acc = [a + b for a, b in zip(acc, vals)]
    inv = 1.0 / nfr
    mean = [a * inv for a in acc]
    adjacent: list[float] = []
    npix = w * h
    for prev, cur in zip(vals_list, vals_list[1:]):
        s = 0.0
        for c in (0, 1, 2):
            s += sum(abs(a - b) for a, b in zip(cur[c::4], prev[c::4]))
        adjacent.append(s / (npix * 3.0))
    readings = {
        "samples": nfr,
        "mean_abs_adjacent": (sum(adjacent) / len(adjacent)) if adjacent else 0.0,
        "max_abs_adjacent": max(adjacent) if adjacent else 0.0,
        "adjacent_mae": adjacent,
    }
    return mean, readings


# ── staging：把仓库 configs 复制到 build/ 下并注入 dev-only 改动（不碰仓库副本）──
def _stage_playground(st: Path, scene_profile: str) -> None:
    (st / "playground.lua").write_text(
        "--!role config engine\n"
        "-- generated by tools/gt_dynamic_seq.py（staging；不碰仓库 configs/）\n"
        "return {\n"
        '    profile = "default",\n'
        "    profiles = {\n"
        f'        default = {{ scene_profile = "{scene_profile}" }},\n'
        "    },\n"
        "}\n",
        encoding="utf-8")


def _patch_optional_file(st: Path, name: str, patches: dict[str, str]) -> None:
    if not patches:
        return
    path = st / name
    if not path.is_file():
        raise GtError(f"staging 缺 {path}（--config-base 不完整？）")
    for key, val in patches.items():
        try:
            smoke.patch_lua(path, key, val)
        except SystemExit as exc:
            raise GtError(f"{path}: 写 {key}={val} 失败") from exc


def stage_configs(base: Path, st: Path, preset: dict, *, mode: str,
                  size: tuple[int, int], render_scale: float, port: int,
                  fixed_hz: int, jitter_period: int, rtgi_params: dict | None) -> None:
    """把 base 配置复制到 st 并按 mode=lr|gt 注入（交付 configs/ 原样不动）。"""
    if not base.is_dir():
        raise GtError(f"--config-base {base} 不是目录")
    if st.exists():
        shutil.rmtree(st)
    shutil.copytree(base, st)
    runtime = st / "runtime.lua"
    smoke.patch_lua(runtime, "headless", "true")
    smoke.patch_lua(runtime, "headless_size", f"{{ {size[0]}, {size[1]} }}")
    smoke.patch_lua(runtime, "render_scale", repr(float(render_scale)))
    if mode == "lr":
        smoke.patch_lua(runtime, "aa", '"fsr"')
        smoke.patch_lua(runtime, "fsr.fixed_frame_time_ms",
                        f"{1000.0 / float(fixed_hz):.9g}")
    else:
        smoke.patch_lua(runtime, "aa", '"off"')
        if rtgi_params is not None:
            gts.stage_rtgi_params(runtime, rtgi_params)
        gts.set_jitter_only_period(st / "scene.lua", jitter_period)
    _stage_playground(st, str(preset["scene_profile"]))
    _patch_optional_file(st, "runtime.lua", dict(preset.get("runtime", {})))
    _patch_optional_file(st, "camera.lua", dict(preset.get("camera", {})))
    _patch_optional_file(st, "scene.lua", dict(preset.get("scene", {})))
    if preset.get("animation"):
        _patch_optional_file(st, "runtime.lua",
                             {f"animation.{k}": v for k, v in dict(preset["animation"]).items()})
    sim = st / "sim.lua"
    smoke.patch_lua(sim, "mode", '"deterministic"')
    smoke.patch_lua(sim, "fixed_hz", str(fixed_hz))
    diag = st / "diagnostics.lua"
    smoke.patch_or_append_lua(diag, "rpc", "true")
    smoke.patch_or_append_lua(diag, "rpc_port", str(port))


# ── RPC/进程小工具 ───────────────────────────────────────────────────────────
def _pick_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def _rpc(port: int, path: str, body: dict | None = None, timeout: float = 30) -> dict:
    try:
        return regress._rpc(port, path, body, timeout=timeout)
    except Exception as exc:  # regress.RegressError / 连接错误
        raise GtError(f"RPC {path} 失败：{exc}") from exc


def _wait_state(port: int, proc: subprocess.Popen, timeout: int) -> dict:
    return gts.wait_state(port, proc, timeout)


def _quit(proc: subprocess.Popen, port: int) -> None:
    try:
        _rpc(port, "/quit", {}, timeout=10)
    except Exception:
        pass
    try:
        proc.wait(timeout=30)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()


def _log_errors(log_path: Path) -> None:
    log = log_path.read_text(encoding="utf-8", errors="replace")
    errors = [ln for ln in log.splitlines() if "[error]" in ln]
    if errors:
        raise GtError(f"引擎日志有 {len(errors)} 条 [error]（首条：{errors[0][:200]}）— {log_path}")


def _run_engine(staging: Path, log_path: Path, timeout: int, port: int, body):
    """起引擎 → wait RPC → wait /state → body(proc, port, state) → 退出。

    `port` 必须与 stage_configs 写进 diagnostics.lua 的 rpc_port 相同（唯一来源 = 调用方
    先选口再 stage，避免「配置里一个口、工具连另一个口」的 30s 超时假红）。日志 error 行
    由调用方在退出后 `_log_errors` 统一核对（保持与 1A 同一口径）。
    """
    exe = BUILD_KDX / EXE_NAME
    if not exe.is_file():
        raise GtError(f"找不到 {exe}（先 just build）")
    smoke.single_instance_or_die()
    env = dict(os.environ, KDX_CONFIG_DIR=str(staging))
    with log_path.open("w", encoding="utf-8") as logf:
        proc = subprocess.Popen([str(exe)], cwd=BUILD_KDX, env=env,
                                stdout=logf, stderr=subprocess.STDOUT)
        try:
            regress._wait_rpc(port, proc, timeout, log_hint=str(log_path))
            state = _wait_state(port, proc, timeout)
            return body(proc, port, state)
        finally:
            _quit(proc, port)
            if proc.returncode not in (0, None):
                raise GtError(f"引擎退出码 {proc.returncode} — {log_path}")


def _read_manifest(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception as exc:
        raise GtError(f"读 manifest 失败 {path}: {exc}") from exc


# ── 采集：LR 进程 ────────────────────────────────────────────────────────────
def _capture_lr(out: Path, base: Path, preset: dict, args, size: tuple[int, int],
                fixed_hz: int, start_frame: int, total: int) -> dict:
    st = STAGING_ROOT / "lr"
    port = _pick_port()
    # 先 stage（port 需在 stage 前已知：用配置里 diagnostics rpc_port 与启动 port 同源）
    # stage_configs 自己写 port 参数，所以这里传 port。为与 _run_engine 一致，
    # _run_engine 用同一 port（重新构造）。
    stage_configs(base, st, preset, mode="lr", size=size, render_scale=args.render_scale,
                  port=port, fixed_hz=fixed_hz, jitter_period=0, rtgi_params=None)
    log_path = out / "engine_lr.log"
    raw_dir = out / "capture" / "lr_raw"
    result: dict = {}

    def body(proc, rpc_port, state):
        facts = graph_facts(state)
        check_lr_graph(facts)
        render = state.get("render", {})
        if abs(float(render.get("scale", -1)) - args.render_scale) > 1e-6:
            raise GtError(f"LR render_scale 生效值 {render.get('scale')} ≠ {args.render_scale}")
        if (int(render.get("windowWidth", 0)), int(render.get("windowHeight", 0))) != size:
            raise GtError(f"LR 后缓冲尺寸 {render.get('windowWidth')}x{render.get('windowHeight')} "
                          f"≠ 请求 {size[0]}x{size[1]}")
        body_req = {
            "dir": str(raw_dir), "prefix": "raw_",
            "attachments": ["ao_applied", "scene_hdr", "depth", "velocity"],
            "frames": total, "start_frame": start_frame,
        }
        print(f"[gt-dyn] LR RPC /readback frames={total} start_frame={start_frame} "
              f"size={size[0]}x{size[1]} render_scale={args.render_scale}")
        res = _rpc(rpc_port, "/readback", body_req, timeout=max(120, args.timeout))
        frames_json = res.get("frames")
        if not isinstance(frames_json, list) or len(frames_json) != total:
            raise GtError(f"LR 缺帧：回包 frames 条数 "
                          f"{len(frames_json) if isinstance(frames_json, list) else '?'} ≠ {total}")
        mans = []
        for entry in frames_json:
            mp = Path(entry["manifest"])
            if not mp.is_file():
                raise GtError(f"LR 缺帧 manifest {mp}")
            mans.append((entry, _read_manifest(mp)))
        nums = [int(m.get("frame", -1)) for _, m in mans]
        if nums[0] != start_frame:
            raise GtError(f"LR 首帧 {nums[0]} ≠ start_frame {start_frame}")
        for i in range(1, len(nums)):
            if nums[i] != nums[i - 1] + 1:
                raise GtError(f"LR 帧号不连续：{nums[i - 1]} → {nums[i]}")
        result.update({"facts": facts, "mans": mans, "frames_json": frames_json,
                       "render": render, "raw_dir": raw_dir, "state": state})
        return result

    try:
        _run_engine(st, log_path, args.timeout, port, body)
    except GtError:
        raise
    _log_errors(log_path)
    # 校验 LR 每帧 stepIndex 连续 + jitter/exposure/fdt 字段
    period = int(result["facts"]["fsr"]["jitterPhase"])
    mans = result["mans"]
    step_prev = None
    for i, (entry, man) in enumerate(mans):
        st_idx = int(man.get("stepIndex", -1))
        if i > 0 and st_idx != step_prev + 1:
            raise GtError(f"LR 第 {i} 帧 stepIndex {st_idx} 不连续（前 {step_prev}）"
                          "——sim.mode 不是 deterministic 或中途丢步？")
        step_prev = st_idx
        vp = man.get("viewProjection", {})
        jp = vp.get("jitterPx")
        if not (isinstance(jp, list) and len(jp) == 2 and all(math.isfinite(float(v)) for v in jp)):
            raise GtError(f"LR 帧 {man.get('frame')}: 缺/坏 jitterPx {jp!r}")
        if abs(float(jp[0])) > 0.5001 or abs(float(jp[1])) > 0.5001:
            raise GtError(f"LR 帧 {man.get('frame')}: jitterPx {jp} 超出 ±0.5 工作点")
        expo = float(man.get("exposure", 0.0))
        if not (math.isfinite(expo) and expo > 0.0):
            raise GtError(f"LR 帧 {man.get('frame')}: exposure={expo!r} 非法")
        fdt = float(man.get("frameTimeDeltaMs", -1.0))
        want_ms = 1000.0 / float(fixed_hz)
        if abs(fdt - want_ms) > 1e-3:
            raise GtError(f"LR 帧 {man.get('frame')}: frameTimeDeltaMs={fdt} ≠ 固定值 {want_ms}"
                          "（fsr.fixed_frame_time_ms 没生效 / 仍在读墙钟？）")
        # 附件存在 + 格式
        for att_name, (_, fmt) in INPUT_ATTACHMENTS.items():
            meta, _ = read_attachment_bin(Path(entry["manifest"]).parent, man, att_name)
            if meta["formatTag"] != fmt:
                raise GtError(f"LR 帧 {man.get('frame')} 附件 {att_name}: 格式 "
                              f"{meta['formatTag']} ≠ {fmt}")
    jps = {tuple(round(float(v), 6) for v in m["viewProjection"]["jitterPx"])
           for _, m in mans}
    if len(jps) < 2 or all(tuple(float(v) for v in m["viewProjection"]["jitterPx"]) == (0.0, 0.0)
                           for _, m in mans):
        raise GtError("LR 输入帧的 jitterPx 全同/全零（FSR 抖动没生效？）")
    result["jitter_period"] = period
    return result


# ── 采集：GT 进程（冻结状态逐帧抓 jitter 样本）────────────────────────────────
def _wait_control(port: int, proc: subprocess.Popen, want_step: int | None,
                  timeout: int) -> dict:
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise GtError(f"GT 引擎在等待 sim/control 时退出（rc={proc.returncode}）")
        try:
            rep = _rpc(port, "/sim/control", None, timeout=10)
            st = rep.get("state", {})
            ok_paused = st.get("paused") is True
            if want_step is None:
                if ok_paused:
                    # 再取一次确认 stepIndex 已稳定（暂停生效在下一个帧边界）
                    time.sleep(0.05)
                    st2 = _rpc(port, "/sim/control", None, timeout=10).get("state", {})
                    if st2.get("stepIndex") == st.get("stepIndex") and st2.get("paused") is True:
                        return st2
            elif ok_paused and int(st.get("pendingSteps", -1)) == 0 \
                    and int(st.get("stepIndex", -1)) == want_step:
                return st
            last = json.dumps(st, ensure_ascii=False)
        except GtError as exc:
            last = str(exc)
        time.sleep(0.02)
    raise GtError(f"{timeout}s 内未达到 sim/control 目标（want_step={want_step}）：{last}")


def _capture_gt(out: Path, base: Path, preset: dict, args, size: tuple[int, int],
                fixed_hz: int, lr_states: list[dict], gt_params: dict,
                jitter_period: int, n_samples: int) -> dict:
    st = STAGING_ROOT / "gt"
    port = _pick_port()
    stage_configs(base, st, preset, mode="gt", size=size, render_scale=1.0,
                  port=port, fixed_hz=fixed_hz, jitter_period=jitter_period,
                  rtgi_params=gt_params)
    log_path = out / "engine_gt.log"
    raw_root = out / "capture" / "gt_raw"
    result: dict = {"states": [], "facts": None}

    def body(proc, rpc_port, state):
        facts = graph_facts(state)
        check_gt_graph(facts, gt_params)
        gts.check_graph_not_temporal(state, gt_params)
        render = state.get("render", {})
        if abs(float(render.get("scale", -1)) - 1.0) > 1e-6:
            raise GtError(f"GT render_scale 生效值 {render.get('scale')} ≠ 1.0")
        if (int(render.get("windowWidth", 0)), int(render.get("windowHeight", 0))) != size:
            raise GtError(f"GT 后缓冲尺寸 {render.get('windowWidth')}x{render.get('windowHeight')} "
                          f"≠ 请求 {size[0]}x{size[1]}")
        result["facts"] = facts
        # 暂停并等稳定
        _rpc(rpc_port, "/sim/control", {"paused": True}, timeout=10)
        ctl = _wait_control(rpc_port, proc, None, args.timeout)
        cur = int(ctl["stepIndex"])
        print(f"[gt-dyn] GT 已暂停于 stepIndex={cur}（LR 首状态 {lr_states[0]['stepIndex']}）")
        if cur > int(lr_states[0]["stepIndex"]):
            raise GtError(
                f"GT 进程暂停时 stepIndex={cur} 已越过 LR 首状态 {lr_states[0]['stepIndex']}："
                "内核无 rewind；请抬高 --start-frame（让 LR 起始帧更晚）")
        states_out = []
        # 固定绝对帧锚（跨两跑同采样帧号 = 同 jitter 相位 / 同 RTGI 帧种子 ⟹ GT 哈希可复现）：
        # GT 进程 paused 时仍按渲染帧推进 frameId，RPC 到达时机决定「当前帧」，若用相对
        # 采集则两跑采样帧号差 1 帧（jitter 相位与逐帧随机种子都变）。这里把每个状态的
        # N 帧样本钉在固定网格 `base + idx*stride`：base 取「首状态 stepIndex + 64」
        # （deterministic 下 stepIndex≈frameId，步进到首状态约停在 target 帧，留 64 帧余量），
        # stride = N + 32（N 帧采集 + 至少 32 帧给下一次单步与 RPC 往返）。
        base_anchor = max(int(args.start_frame), int(lr_states[0]["stepIndex"])) + 64
        stride = n_samples + 32
        prev_capture_end = None
        for idx, lr_state in enumerate(lr_states):
            target = int(lr_state["stepIndex"])
            if target < cur:
                raise GtError(f"GT 状态回退：stepIndex 当前 {cur} > 目标 {target}（无 rewind）")
            if target > cur:
                _rpc(rpc_port, "/sim/control", {"step": target - cur}, timeout=10)
                ctl = _wait_control(rpc_port, proc, target, args.timeout)
                cur = target
            else:
                # 已在目标步：仍确认 paused/pending=0
                ctl = _wait_control(rpc_port, proc, target, args.timeout)
            anchor = base_anchor + idx * stride
            now_frame = int(ctl.get("frame", 0))
            if now_frame >= anchor:
                raise GtError(
                    f"GT 状态 {idx}: 当前帧 {now_frame} 已越过固定锚点 {anchor}"
                    "（RPC/步进余量不足；--start-frame 增大或减小并发负载）")
            if prev_capture_end is not None and anchor <= prev_capture_end:
                raise GtError(f"GT 状态 {idx}: 锚点 {anchor} 与上一状态样本帧重叠（stride 过小）")
            # 冻结状态下连拍 N 帧抖动样本，钉在绝对帧锚 anchor 上
            cdir = raw_root / f"s{idx:04d}"
            res = _rpc(rpc_port, "/readback",
                       {"dir": str(cdir), "prefix": "raw_",
                        "attachments": ["scene_hdr"], "frames": n_samples,
                        "start_frame": anchor},
                       timeout=max(120, args.timeout))
            got_anchor = res.get("frames")
            if isinstance(got_anchor, list) and got_anchor:
                first_f = int(got_anchor[0].get("frame", -1))
                if first_f != anchor:
                    raise GtError(f"GT 状态 {idx}: 首样本帧 {first_f} ≠ 锚点 {anchor}")
            fjs = res.get("frames")
            if not isinstance(fjs, list) or len(fjs) != n_samples:
                raise GtError(f"GT 状态 {idx}: 回包 frames 条数 ≠ {n_samples}")
            samples = []
            for e in fjs:
                mp = Path(e["manifest"])
                if not mp.is_file():
                    raise GtError(f"GT 缺样本 manifest {mp}")
                samples.append((e, _read_manifest(mp)))
            frames_got = [int(m.get("frame", -1)) for _, m in samples]
            if frames_got != list(range(anchor, anchor + n_samples)):
                raise GtError(f"GT 状态 {idx}: 样本帧 {frames_got} ≠ 锚点区 "
                              f"{anchor}..{anchor + n_samples - 1}（缺帧/锚点漂移）")
            prev_capture_end = anchor + n_samples - 1
            states_out.append({"idx": idx, "stepIndex": target, "dir": cdir,
                               "anchor": anchor, "frames_json": fjs, "samples": samples})
            print(f"[gt-dyn] GT 状态 {idx+1}/{len(lr_states)} stepIndex={target} "
                  f"anchor={anchor} 样本 {n_samples} 帧（frames={frames_got}）")
        result["states"] = states_out
        return result

    try:
        _run_engine(st, log_path, args.timeout, port, body)
    except GtError:
        raise
    _log_errors(log_path)
    log = log_path.read_text(encoding="utf-8", errors="replace")
    result["log_actual"] = gts.validate_log_profile(log, gt_params, log_path)
    result["raw_root"] = raw_root
    return result


# ── 组装数据集（均值/拷贝/哈希/manifest/README）───────────────────────────────
def _copy_and_hash(src: Path, dst: Path) -> str:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dst)
    return sha256_file(dst)


def _mean_state_gt(gt_state: dict, lr_state: dict, n_samples: int,
                   min_adjacent_mae: float) -> tuple[bytes, dict, dict, list]:
    """对一个状态的 N 帧 GT 样本做校验 + 均值；返回 (gt_files_info, gt_readings, sample_states)。"""
    samples = gt_state["samples"]
    if len(samples) != n_samples:
        raise GtError(f"GT 状态 {gt_state['idx']}: 样本数 {len(samples)} ≠ {n_samples}")
    lr_hash = lr_state["stateHash"]
    vals_list = []
    jitter_px = []
    frames = []
    sample_states = []
    sample_hashes = []
    for k, (entry, man) in enumerate(samples):
        sp = state_payload(man)
        sh = state_hash(sp)
        sample_states.append(sp)
        sample_hashes.append(sh)
        if sh != lr_hash:
            raise GtError(
                f"GT 状态 {gt_state['idx']} 样本 {k} 的 stateHash={sh[:12]}… ≠ LR {lr_hash[:12]}…"
                f"（GT step={sp['stepIndex']} sim={sp['simHash']} vs LR step={lr_state['stepIndex']} "
                f"sim={lr_state['simHash']}；相机/位姿不一致？）")
        if sp["stepIndex"] != int(lr_state["stepIndex"]):
            raise GtError(f"GT 状态 {gt_state['idx']} 样本 {k}: stepIndex {sp['stepIndex']} ≠ "
                          f"{lr_state['stepIndex']}")
        vp = man.get("viewProjection", {})
        jp = [float(v) for v in vp.get("jitterPx", [])]
        if len(jp) != 2 or not all(math.isfinite(v) for v in jp):
            raise GtError(f"GT 状态 {gt_state['idx']} 样本 {k}: 缺/坏 jitterPx {jp!r}")
        if abs(jp[0]) > 0.5001 or abs(jp[1]) > 0.5001:
            raise GtError(f"GT 状态 {gt_state['idx']} 样本 {k}: jitterPx {jp} 超出 ±0.5")
        jitter_px.append(jp)
        frames.append(int(man.get("frame", -1)))
        md, payload = read_attachment_bin(Path(entry["manifest"]).parent, man, "scene_hdr")
        if md["formatTag"] != "rgba16_sfloat":
            raise GtError(f"GT 样本 scene_hdr 格式 {md['formatTag']} ≠ rgba16_sfloat")
        vals_list.append(decode_half_payload(payload, Path(entry["manifest"]).parent / "scene_hdr",
                                             md["width"], md["height"]))
    if len(set(sample_hashes)) != 1:
        raise GtError(f"GT 状态 {gt_state['idx']}: 同状态 N 帧 stateHash 不一致（状态在冻结期漂移）")
    for k in range(1, len(frames)):
        if frames[k] != frames[k - 1] + 1:
            raise GtError(f"GT 状态 {gt_state['idx']}: 样本帧号不连续 {frames}")
    jset = {tuple(round(v, 6) for v in p) for p in jitter_px}
    if len(jset) != len(jitter_px) or all(tuple(p) == (0.0, 0.0) for p in jitter_px):
        raise GtError(f"GT 状态 {gt_state['idx']}: jitterPx 全零/重复（关抖动或周期 < N？）"
                      f" jitterPx={jitter_px}")
    w, h = md["width"], md["height"]
    mean, readings = mean_gt_frames(vals_list, w, h)
    gts.validate_jitter_active(readings["adjacent_mae"], min_adjacent_mae)
    payload = array.array("f", mean)
    if sys.byteorder != "little":
        payload.tobytes()  # no-op; byteswap below
        payload.byteswap()
    encoded = gts.encode_raw(w, h, "rgba32_sfloat", payload.tobytes())
    gt_info = {
        "file": f"frames/{gt_state['idx']:04d}/gt/gt_scene_hdr.bin",
        "format": "rgba32_sfloat",
        "width": w,
        "height": h,
        "bytes": len(encoded),
        "frameNumbers": frames,
        "jitterPx": jitter_px,
        "samples": n_samples,
        "adjacentMae": readings["adjacent_mae"],
        "meanAbsAdjacent": readings["mean_abs_adjacent"],
        "maxAbsAdjacent": readings["max_abs_adjacent"],
    }
    return encoded, gt_info, readings, sample_states


def _write_readme(out: Path, manifest: dict) -> None:
    res = manifest["resolution"]
    txt = f"""# 动态配对数据集：{manifest['name']}

由 `tools/gt_dynamic_seq.py generate` 生成（dev-only；数据目录不入 git）。
场景/运动：{manifest['preset']} — {manifest['description']}
状态轨迹：warmup={manifest['timing']['warmup']} + window={manifest['timing']['window']}；
固定 dt={manifest['timing']['dtSeconds']:.9g}s（sim.mode=deterministic, fixed_hz={manifest['timing']['fixed_hz']}）；
FSR frameTimeDelta={manifest['timing']['frameTimeDeltaMs']} ms（定值）。
分辨率：输出/upscale={res['output'][0]}x{res['output'][1]}；LR 渲染={res['render'][0]}x{res['render'][1]}
（render_scale={res['render_scale']}）；GT 参考渲染=输出分辨率（render_scale=1.0）。
jitter：GT 参考 = aa=off + taa.jitter_only_period={manifest['jitter']['gt']['period']}，
每状态 {manifest['jitter']['gt']['samples_per_state']} 帧线性 HDR 均值；LR 输入 =
FSR 抖动（周期 {manifest['jitter']['lr']['period']}），逐帧 `jitterPx` / `contentShiftPx` 记录在 manifest。
RTGI：GT = `{manifest['rtgi']['gt']['profile']}`（state-only 高采样参考）；LR = 交付推理默认管线。
状态哈希：`stateHash = sha256(canonical(stepIndex, simHash, camera 位姿, exposure, near, far))`；
同状态 N 帧 GT 与对应 LR 帧的 stateHash 必须逐位相等（不含 jitter 相位）。

## 目录

- `frames/<idx>/inputs/color.bin`    = `ao_applied`（FSR 色输入链头，rgba16_sfloat，KDXRAW01）
- `frames/<idx>/inputs/scene_hdr.bin`= `scene_hdr`（tonemap 前线性 HDR，rgba16_sfloat）
- `frames/<idx>/inputs/depth.bin`    = `depth`（D32_SFLOAT 原字节，格式 tag `d32_sfloat`）
- `frames/<idx>/inputs/velocity.bin` = `velocity`（rgba16_sfloat；`.xy` = prev−cur 渲染像素，
  `.z` 有效位，`.w` 蒙皮 prepass 标记；**基空间 un-jittered**，与 FSR 契约 §1/§3 一致）
- `frames/<idx>/gt/gt_scene_hdr.bin` = N 帧抖动样本逐像素线性 HDR 均值（rgba32_sfloat）
- `capture_manifests/`               = 引擎原始 `/readback` manifest 副本
- `manifest.json`                    = 唯一机器可读清单（含逐文件 sha256 / 状态哈希 / 相机位姿 /
                                       jitter 序列 / RTGI profile 请求值+日志回声 / 图事实）

## 校验

    python3 tools/gt_dynamic_seq.py validate {out}

fail-fast 判据：缺帧/帧号不连续/错尺寸/非有限值/状态哈希不一致（错配对）/GT 同状态漂移/
GT 或 LR jitter 关闭或重复/混入时域 pass 或附件/错误 RTGI profile/附件名格式不符/哈希不符。
"""
    (out / "README.md").write_text(txt, encoding="utf-8")


def generate(args: argparse.Namespace) -> int:
    preset = dict(PRESETS[args.preset]) if args.preset else {}
    if args.preset and args.preset not in PRESETS:
        raise GtError(f"未知 preset {args.preset!r}（可用：{sorted(PRESETS)}）")
    # 逐项覆写（演示/反锚用）
    if args.scene_profile:
        preset["scene_profile"] = args.scene_profile
    if args.camera_yaw is not None:
        preset.setdefault("camera", {})["frame_yaw"] = repr(args.camera_yaw)
    if args.camera_dolly is not None:
        preset.setdefault("camera", {})["frame_dolly"] = repr(args.camera_dolly)
    if args.camera_dolly_amplitude is not None:
        preset.setdefault("camera", {})["frame_dolly_amplitude"] = repr(args.camera_dolly_amplitude)
        preset.setdefault("camera", {})["frame_dolly_period"] = repr(args.camera_dolly_period)
    if args.camera_yaw is None and args.camera_dolly is None \
            and args.camera_dolly_amplitude is None and args.camera_yaw == 0.0:
        pass
    if not preset.get("scene_profile"):
        raise GtError("必须给 --preset 或 --scene-profile")
    if args.start_frame is None:
        args.start_frame = int(preset.get("start_frame", 64))
    if args.warmup < 1 or args.window < 1:
        raise GtError("--warmup / --window 必须 ≥ 1")
    if args.n_gt < 2:
        raise GtError("--n-gt 必须 ≥ 2（单帧不是抖动均值 GT）")
    if args.jitter_period < args.n_gt:
        raise GtError(f"--jitter-period {args.jitter_period} < --n-gt {args.n_gt}：样本会重复相位")
    size = smoke.parse_size(args.size)
    if size is None:
        raise GtError("--size 需要 WxH")
    if not (0.25 <= args.render_scale <= 1.0):
        raise GtError("--render-scale 合法域 [0.25, 1.0]")
    total = args.warmup + args.window
    gt_params = gts.resolve_rtgi_params(args.gt_rtgi_profile)
    out = Path(args.out).resolve() if args.out else \
        (ROOT / "build" / "gt_dataset" / (args.name or args.preset or "seq"))
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / "capture" / "lr_raw").mkdir(parents=True)
    t0 = time.monotonic()
    base = Path(args.config_base).resolve()
    # 1) LR 采集
    lr = _capture_lr(out, base, preset, args, size, args.fixed_hz, args.start_frame, total)
    # 2) 组装 LR 每帧状态（供 GT 目标 + 配对哈希）
    lr_states = []
    for idx, (entry, man) in enumerate(lr["mans"]):
        sp = state_payload(man)
        lr_states.append({
            "idx": idx,
            "manifest": man,
            "entry": entry,
            "state": sp,
            "stateHash": state_hash(sp),
            "stepIndex": int(sp["stepIndex"]),
        })
    # 3) GT 采集
    gt = _capture_gt(out, base, preset, args, size, args.fixed_hz, lr_states,
                     gt_params, args.jitter_period, args.n_gt)
    # 4) 组装 frames
    t_assemble = time.monotonic()
    frames_out = []
    readings = []
    total_bytes = 0
    for idx, lr_st in enumerate(lr_states):
        man = lr_st["manifest"]
        lr_dir = Path(lr_st["entry"]["manifest"]).parent
        fdir = out / "frames" / f"{idx:04d}"
        inputs = {}
        for att_name, (fname, _fmt) in INPUT_ATTACHMENTS.items():
            meta, _payload = read_attachment_bin(lr_dir, man, att_name)
            src = lr_dir / next(a["file"] for a in man["attachments"]
                                if a.get("name") == att_name)
            rel = f"frames/{idx:04d}/inputs/{fname}.bin"
            digest = _copy_and_hash(src, out / rel)
            inputs[fname] = {
                "file": rel, "attachment": att_name,
                "format": meta["formatTag"], "width": meta["width"], "height": meta["height"],
                "bytes": src.stat().st_size, "sha256": digest,
            }
            total_bytes += src.stat().st_size
        gst = gt["states"][idx]
        encoded, gt_info, gt_readings, sample_states = _mean_state_gt(
            gst, lr_st, args.n_gt, args.min_adjacent_mae)
        gt_path = out / f"frames/{idx:04d}/gt/gt_scene_hdr.bin"
        gt_path.parent.mkdir(parents=True, exist_ok=True)
        gt_path.write_bytes(encoded)
        gt_info["sha256"] = hashlib.sha256(encoded).hexdigest()
        total_bytes += len(encoded)
        # 引擎 manifest 副本（审计）
        cm_lr = out / "capture_manifests" / "lr" / f"f{int(man['frame'])}.json"
        cm_lr.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(Path(lr_st["entry"]["manifest"]), cm_lr)
        cm_gt_dir = out / "capture_manifests" / "gt" / f"s{idx:04d}"
        cm_gt_dir.mkdir(parents=True, exist_ok=True)
        for k, (e, sm) in enumerate(gst["samples"]):
            shutil.copyfile(Path(e["manifest"]), cm_gt_dir / f"{k:02d}_f{int(sm['frame'])}.json")
            shutil.copyfile(Path(e["manifest"]), cm_gt_dir / f"{k:02d}_f{int(sm['frame'])}.json")
        vp = man["viewProjection"]
        jp = [float(v) for v in vp["jitterPx"]]
        period = int(lr["facts"]["fsr"]["jitterPhase"])
        lr_frame = int(man["frame"])
        # 记录 jitter 相位（引擎 taaSystem 吃 ft.frameId；manifest.frame = frameId+1，
        # 由 LR 首帧 jitterPx 与 Halton(phase) 的实测对应钉住）
        lr_phase = ((lr_frame - 1) % period) + 1 if period > 0 else 0
        frames_out.append({
            "idx": idx,
            "phase": "warmup" if idx < args.warmup else "window",
            "stepIndex": lr_st["stepIndex"],
            "simHash": lr_st["state"]["simHash"],
            "stateHash": lr_st["stateHash"],
            "state": lr_st["state"],
            "inputs": inputs,
            "lr": {
                "frame": lr_frame,
                "jitterPx": jp,
                "contentShiftPx": [jp[0], -jp[1]],
                "jitterPhase": lr_phase,
                "jitterPeriod": period,
                "exposure": float(man.get("exposure", 0.0)),
                "frameTimeDeltaMs": float(man.get("frameTimeDeltaMs", -1.0)),
                "renderOrigin": man.get("renderOrigin"),
                "viewProjection": vp,
                "manifestCopy": str(cm_lr.relative_to(out)),
            },
            "gt": {
                **gt_info,
                "sampleStates": sample_states,
                "manifestCopyDir": str(cm_gt_dir.relative_to(out)),
            },
        })
        readings.append({
            "idx": idx,
            "phase": frames_out[-1]["phase"],
            "stepIndex": lr_st["stepIndex"],
            "stateHash": lr_st["stateHash"],
            "gtAdjacentMae": gt_readings["adjacent_mae"],
            "gtMeanAbsAdjacent": gt_readings["mean_abs_adjacent"],
        })
    # 5) 额外运动存在性读数（velocity 非零像素；按 preset expect 判）
    def _vel_stats(frame_idx: int) -> dict:
        f = frames_out[frame_idx]["inputs"]["velocity"]
        p = out / f["file"]
        _meta, payload = gts.parse_raw(p)
        vals = decode_half_payload(payload, p, f["width"], f["height"])
        mag2_max = 0.0
        nz = 0
        for i in range(0, len(vals), 4):
            vx, vy = vals[i + 1] if False else vals[i], vals[i + 1]
            # rgba16: .x/.y = velocity px
            m2 = vx * vx + vy * vy
            if m2 > mag2_max:
                mag2_max = m2
            if m2 > 1e-10:
                nz += 1
        return {"nonzeroPixels": nz, "maxSpeedPx": math.sqrt(mag2_max),
                "pixels": f["width"] * f["height"]}
    vel0 = _vel_stats(0)
    vel_last = _vel_stats(len(frames_out) - 1)
    expect = preset.get("expect", "")
    cam_changed = len({json.dumps(frames_out[i]["state"]["camera"], sort_keys=True)
                       for i in range(len(frames_out))}) > 1
    if expect == "static":
        if cam_changed:
            raise GtError("preset 期望 static 但相机位姿在序列内变化")
    elif expect == "camera":
        if not cam_changed:
            raise GtError("preset 期望 camera motion 但相机位姿恒定（frame_yaw/dolly 没生效？）")
    elif expect == "object":
        if cam_changed:
            raise GtError("preset 期望 object motion（静止相机）但相机位姿变化")
        if max(vel0["maxSpeedPx"], vel_last["maxSpeedPx"]) < 1e-4:
            raise GtError("preset 期望 object motion 但速度场相机/物体分量恒 0"
                          "（motion/animation 激励没生效？）")
    # 清理 raw 大文件（已拷贝 needed bins；保留 manifests 与日志）
    for d in (out / "capture" / "lr_raw", out / "capture" / "gt_raw"):
        if d.exists():
            shutil.rmtree(d)
    for d in (out / "capture",):
        if d.exists() and not any(d.iterdir()):
            d.rmdir()
    t1 = time.monotonic()
    gt_profile_req = {k: gt_params[k] for k in gts.RTGI_PROFILE_KEYS}
    manifest = {
        "schema": SCHEMA,
        "name": args.name or args.preset or out.name,
        "created_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "hostname": socket.gethostname(),
        "git_commit": subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
                                     capture_output=True, text=True).stdout.strip(),
        "preset": args.preset or "custom",
        "description": preset.get("description", ""),
        "seed": args.seed,
        "scene_profile": preset["scene_profile"],
        "config_base": str(base),
        "motion": {
            "camera": preset.get("camera", {}),
            "scene": preset.get("scene", {}),
            "animation": preset.get("animation", {}),
            "expect": expect,
        },
        "timing": {
            "warmup": args.warmup,
            "window": args.window,
            "total_frames": total,
            "fixed_hz": args.fixed_hz,
            "dtSeconds": 1.0 / float(args.fixed_hz),
            "frameTimeDeltaMs": float(lr["mans"][0][1].get("frameTimeDeltaMs", -1.0)),
            "sim_mode": "deterministic",
        },
        "resolution": {
            "output": [size[0], size[1]],
            "upscale": [size[0], size[1]],
            "render": [int(lr["render"].get("renderWidth", 0)),
                       int(lr["render"].get("renderHeight", 0))],
            "render_scale": float(args.render_scale),
            "gt_render_scale": 1.0,
            "gt_render": [size[0], size[1]],
        },
        "frame_range": {
            "lr_frame_numbers": [int(m["frame"]) for _, m in lr["mans"]],
            "first_step_index": lr_states[0]["stepIndex"],
            "last_step_index": lr_states[-1]["stepIndex"],
            "start_frame": args.start_frame,
        },
        "jitter": {
            "gt": {
                "kind": "taa.jitter_only_period (Halton(2,3) ±0.5px)",
                "attachment": "scene_hdr",
                "period": args.jitter_period,
                "samples_per_state": args.n_gt,
                "min_adjacent_mae": args.min_adjacent_mae,
            },
            "lr": {
                "kind": "fsr_jitter (Halton(2,3) ±0.5px, vendor phase count)",
                "period": int(lr["jitter_period"]),
                "frameIdOffset": -1,
            },
        },
        "rtgi": {
            "gt": {
                "profile": args.gt_rtgi_profile,
                "requested": gt_profile_req,
                "actual_from_log": gt["log_actual"],
                "graph_checked": True,
                "log_profile_checked": True,
            },
            "lr": {
                "profile": "delivery_default",
                "note": "输入侧按推理时交付 RTGI 管线抓（configs/runtime.lua 原样）",
                "graph_checked": True,
            },
        },
        "formats": {
            "container": "KDXRAW01 (64B header + raw payload, top-down, row-packed)",
            "color": "rgba16_sfloat (linear HDR pre-upscale; ao_applied)",
            "scene_hdr": "rgba16_sfloat (linear HDR pre-tonemap)",
            "depth": "d32_sfloat (raw bytes, 4B/px)",
            "velocity": "rgba16_sfloat (.xy prev-cur render pixels, .z valid, .w skin prepass)",
            "gt": "rgba32_sfloat (N-sample linear HDR mean, pre-tonemap)",
        },
        "state_hash": {
            "algorithm": "sha256 over canonical JSON",
            "fields": ["stepIndex", "simHash", "camera", "exposure", "near", "far"],
            "note": "jitter 相位与分辨率矩阵不进状态哈希（采样/渲染参数不是场景状态）",
        },
        "graph": {"lr": lr["facts"], "gt": gt["facts"]},
        "frames": frames_out,
        "readings": {
            "velocity": {"first": vel0, "last": vel_last},
            "timing": {
                "lr_seconds": None,  # 分项时间见 engine logs；总时长下面给
                "total_seconds": round(t1 - t0, 3),
                "assemble_seconds": round(t1 - t_assemble, 3),
            },
            "total_bytes": total_bytes,
        },
        "engine_logs": {"lr": "engine_lr.log", "gt": "engine_gt.log"},
        "engine_errors": 0,
    }
    # 填 timings 分项（可由日志/mtime 近似；总时长已实测）
    (out / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                                       encoding="utf-8")
    _write_readme(out, manifest)
    # 生成后立刻自校验（同一次落盘的坏数据直接暴露）
    validate_seq(out)
    print(f"[gt-dyn] 完成 {out} frames={total} (warmup={args.warmup} window={args.window}) "
          f"N={args.n_gt} size={size[0]}x{size[1]} render_scale={args.render_scale} "
          f"total={t1 - t0:.1f}s bytes={total_bytes}")
    for r in readings:
        print(f"[gt-dyn]   frame {r['idx']:02d} {r['phase']:<6} step={r['stepIndex']} "
              f"state={r['stateHash'][:12]}… gt_adj={r['gtMeanAbsAdjacent']:.6g}")
    return 0


# ── 校验器（正反锚的对象；生成后也跑同一份）──────────────────────────────────
def _check_raw_file(path: Path, rec: dict, expected_size: tuple[int, int],
                    expected_formats: tuple[str, ...], what: str) -> bytes:
    if not path.is_file():
        raise GtError(f"缺文件：{path}（{what}）")
    if "sha256" in rec:
        got = sha256_file(path)
        if got != rec["sha256"]:
            raise GtError(f"{path}: sha256 {got[:12]}… ≠ manifest {rec['sha256'][:12]}…（{what}）")
    try:
        meta, payload = gts.parse_raw(path)
    except GtError as exc:
        raise GtError(f"{path}: 容器头不自洽（{what}；错尺寸/错格式）：{exc}") from exc
    if meta["formatTag"] not in expected_formats:
        raise GtError(f"{path}: 格式 {meta['formatTag']!r} ∉ {expected_formats}（{what}）")
    if (meta["width"], meta["height"]) != expected_size:
        raise GtError(f"{path}: 尺寸 {meta['width']}x{meta['height']} ≠ 期望 "
                      f"{expected_size[0]}x{expected_size[1]}（{what}；错尺寸）")
    if "format" in rec and rec["format"] != meta["formatTag"]:
        raise GtError(f"{path}: manifest format {rec.get('format')!r} ≠ 容器 "
                      f"{meta['formatTag']!r}（{what}）")
    if "width" in rec and "height" in rec \
            and (rec["width"], rec["height"]) != (meta["width"], meta["height"]):
        raise GtError(f"{path}: manifest 尺寸 {rec.get('width')}x{rec.get('height')} ≠ 容器"
                      f" {meta['width']}x{meta['height']}（{what}）")
    scan_nonfinite_bits(payload, meta["formatTag"], path)
    return payload


def seq_coverage_via_imgqa(seq: Path, max_sky: float | None = None) -> dict:
    """可选覆盖率读数/筛选用：调 imgqa seq-metrics（唯一量具，不在这里写第二套图像逻辑）。

    `max_sky=None` → 用默认口径（只点名全天空帧，报告用）；给阈值 → 按 `skyFraction >= 阈值`
    点名。返回 summary coverage + 逐帧 skyFraction + flagged 帧下标（不在此判画质）。
    """
    exe = IMGQA_BIN
    if not exe.is_file():
        raise GtError(f"找不到 {exe}（先 cmake --build build --target imgqa，或 just tools-check）")
    threshold = 1.0 if max_sky is None else float(max_sky)
    if not math.isfinite(threshold):
        raise GtError(f"--max-sky-fraction 非法：{threshold!r}")
    with tempfile.TemporaryDirectory(prefix="gt_dyn_cov_") as td:
        out = Path(td) / "seq_metrics.json"
        cmd = [str(exe), "seq-metrics", "--seq", str(seq),
               "--max-sky-fraction", f"{threshold:.9g}", "--json", str(out)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip()[:400]
            raise GtError(f"imgqa seq-metrics 失败 rc={proc.returncode}: {detail}")
        try:
            data = json.loads(out.read_text(encoding="utf-8"))
        except Exception as exc:
            raise GtError(f"imgqa seq-metrics JSON 读不出：{exc}") from exc
    summary = data.get("summary", {}).get("all", {}).get("coverage", {})
    frames = {int(fr["idx"]): float(fr["coverage"]["skyFraction"])
              for fr in data.get("frames", [])}
    return {"threshold": threshold, "summary": summary, "frames": frames,
            "flagged": [int(v) for v in summary.get("flaggedFrames", [])]}


def validate_seq(seq: Path, *, max_sky_fraction: float | None = None,
                 coverage: bool = False) -> dict:
    seq = Path(seq)
    mpath = seq / "manifest.json"
    if not mpath.is_file():
        raise GtError(f"缺 manifest：{mpath}")
    man = _read_manifest(mpath)
    if man.get("schema") != SCHEMA:
        raise GtError(f"schema={man.get('schema')!r} ≠ {SCHEMA}")
    for key in ("timing", "resolution", "jitter", "rtgi", "frames", "graph", "state_hash"):
        if key not in man:
            raise GtError(f"manifest 缺顶层字段 {key!r}")
    timing = man["timing"]
    warmup, window = int(timing.get("warmup", -1)), int(timing.get("window", -1))
    if warmup < 1 or window < 1:
        raise GtError(f"warmup/window 非法：{warmup}/{window}")
    if int(timing.get("fixed_hz", 0)) < 10:
        raise GtError(f"fixed_hz 非法：{timing.get('fixed_hz')!r}")
    frames = man["frames"]
    if not isinstance(frames, list) or len(frames) != warmup + window:
        raise GtError(f"帧数 {len(frames) if isinstance(frames, list) else '?'} ≠ "
                      f"warmup+window={warmup + window}（缺帧）")
    # RTGI profile = state_only_k4（用户 2026-12-31 裁决）
    gtprof = man["rtgi"].get("gt", {})
    if gtprof.get("profile") != GT_RTGI_PROFILE:
        raise GtError(f"GT RTGI profile={gtprof.get('profile')!r} ≠ {GT_RTGI_PROFILE}")
    req = gtprof.get("requested", {})
    if req != gts.RTGI_PROFILES[GT_RTGI_PROFILE]:
        raise GtError(f"GT RTGI requested 与 {GT_RTGI_PROFILE} 定义不符：{req}")
    actual = gtprof.get("actual_from_log", {})
    for k_log, k_req in (("restir_candidates", "rtgi.restir_candidates"),
                         ("restir_history", "rtgi.restir_history"),
                         ("restir_spatial", "rtgi.restir_spatial"),
                         ("denoise_shape", "rtgi.denoise_shape")):
        if actual.get(k_log) != req.get(k_req):
            raise GtError(f"GT RTGI 日志回声 {k_log}={actual.get(k_log)!r} ≠ 请求 "
                          f"{req.get(k_req)!r}（profile 没落到节点体？）")
    # 图形态（混时域 / 缺输入附件）
    glr, ggt = man["graph"].get("lr", {}), man["graph"].get("gt", {})
    check_gt_graph(ggt, req)
    check_lr_graph(glr)
    res = man["resolution"]
    out_sz = tuple(int(v) for v in res["output"])
    render_sz = tuple(int(v) for v in res["render"])
    # 逐帧校验
    prev_lr_frame = None
    prev_step = None
    prev_gt_frames = None
    min_adj = float(man["jitter"]["gt"].get("min_adjacent_mae", 0.0))
    n_samples = int(man["jitter"]["gt"].get("samples_per_state", 0))
    if n_samples < 2:
        raise GtError(f"GT samples_per_state={n_samples} 非法（须 ≥ 2）")
    for i, fr in enumerate(frames):
        if fr.get("idx") != i:
            raise GtError(f"帧 {i}: idx={fr.get('idx')!r} ≠ {i}（缺帧/错序）")
        want_phase = "warmup" if i < warmup else "window"
        if fr.get("phase") != want_phase:
            raise GtError(f"帧 {i}: phase={fr.get('phase')!r} ≠ {want_phase}")
        req_keys = ("stepIndex", "simHash", "stateHash", "state", "inputs", "lr", "gt")
        for k in req_keys:
            if k not in fr:
                raise GtError(f"帧 {i}: 缺字段 {k!r}")
        # 状态哈希一致性（LR / GT / manifest）
        sp = fr["state"]
        if state_hash(sp) != fr["stateHash"]:
            raise GtError(f"帧 {i}: stateHash 与 state 字段不自洽（被改过/错配对）")
        if int(fr["stepIndex"]) != int(sp["stepIndex"]):
            raise GtError(f"帧 {i}: stepIndex {fr['stepIndex']} ≠ state.stepIndex {sp['stepIndex']}")
        if fr["simHash"] != sp["simHash"]:
            raise GtError(f"帧 {i}: simHash 与 state.simHash 不一致")
        if prev_step is not None and int(fr["stepIndex"]) != prev_step + 1:
            raise GtError(f"帧 {i}: stepIndex 不连续 {prev_step} → {fr['stepIndex']}"
                          "（帧不连续/丢步/错帧）")
        prev_step = int(fr["stepIndex"])
        lr = fr["lr"]
        if prev_lr_frame is not None and int(lr["frame"]) != prev_lr_frame + 1:
            raise GtError(f"帧 {i}: LR 帧号不连续 {prev_lr_frame} → {lr['frame']}")
        prev_lr_frame = int(lr["frame"])
        # LR jitter 相位/偏移
        jp = lr.get("jitterPx")
        if not (isinstance(jp, list) and len(jp) == 2
                and all(isinstance(v, (int, float)) and math.isfinite(float(v)) for v in jp)):
            raise GtError(f"帧 {i}: lr.jitterPx 非法 {jp!r}")
        if abs(float(jp[0])) > 0.5001 or abs(float(jp[1])) > 0.5001:
            raise GtError(f"帧 {i}: lr.jitterPx {jp} 超出 ±0.5")
        cshift = lr.get("contentShiftPx")
        if not (isinstance(cshift, list) and len(cshift) == 2
                and abs(float(cshift[0]) - float(jp[0])) < 1e-6
                and abs(float(cshift[1]) + float(jp[1])) < 1e-6):
            raise GtError(f"帧 {i}: lr.contentShiftPx {cshift} ≠ (jx, -jy) {jp}")
        if int(lr.get("jitterPeriod", 0)) <= 0:
            raise GtError(f"帧 {i}: lr.jitterPeriod={lr.get('jitterPeriod')!r} 非法")
        expo = float(lr.get("exposure", 0.0))
        if not (math.isfinite(expo) and expo > 0.0):
            raise GtError(f"帧 {i}: exposure={expo!r} 非法")
        fdt = float(lr.get("frameTimeDeltaMs", -1.0))
        want_ms = 1000.0 / float(timing["fixed_hz"])
        if abs(fdt - want_ms) > 1e-3:
            raise GtError(f"帧 {i}: frameTimeDeltaMs={fdt} ≠ 固定值 {want_ms}（仍在读墙钟？）")
        # 输入文件：存在/哈希/尺寸/格式/非有限
        inputs = fr["inputs"]
        for name in INPUT_NAMES:
            if name not in inputs:
                raise GtError(f"帧 {i}: inputs 缺 {name!r}")
            rec = inputs[name]
            fmt = "d32_sfloat" if name == "depth" else "rgba16_sfloat"
            _check_raw_file(seq / rec["file"], rec, render_sz, (fmt,), f"帧 {i} 输入 {name}")
        # GT：文件 + 样本状态一致 + 抖动多样 + 状态哈希配对
        gt = fr["gt"]
        if int(gt.get("samples", 0)) != n_samples:
            raise GtError(f"帧 {i}: gt.samples={gt.get('samples')!r} ≠ {n_samples}")
        _check_raw_file(seq / gt["file"], gt, out_sz, ("rgba32_sfloat",), f"帧 {i} GT")
        gt_frames = gt.get("frameNumbers", [])
        if not isinstance(gt_frames, list) or len(gt_frames) != n_samples:
            raise GtError(f"帧 {i}: gt.frameNumbers 条数 ≠ {n_samples}")
        for k in range(1, len(gt_frames)):
            if int(gt_frames[k]) != int(gt_frames[k - 1]) + 1:
                raise GtError(f"帧 {i}: GT 样本帧号不连续 {gt_frames}")
        if prev_gt_frames is not None and int(gt_frames[0]) <= int(prev_gt_frames[-1]):
            raise GtError(f"帧 {i}: GT 样本帧号没有前进（跨状态错帧/混录？）")
        prev_gt_frames = gt_frames
        gjp = gt.get("jitterPx", [])
        if not (isinstance(gjp, list) and len(gjp) == n_samples):
            raise GtError(f"帧 {i}: gt.jitterPx 条数 ≠ {n_samples}")
        for k, p in enumerate(gjp):
            if not (isinstance(p, list) and len(p) == 2
                    and all(math.isfinite(float(v)) for v in p)):
                raise GtError(f"帧 {i}: gt.jitterPx[{k}] 非法 {p!r}")
            if abs(float(p[0])) > 0.5001 or abs(float(p[1])) > 0.5001:
                raise GtError(f"帧 {i}: gt.jitterPx[{k}] {p} 超出 ±0.5")
        jset = {tuple(round(float(v), 6) for v in p) for p in gjp}
        if len(jset) != n_samples or all(tuple(float(v) for v in p) == (0.0, 0.0) for p in gjp):
            raise GtError(f"帧 {i}: GT jitterPx 全零/重复（关抖动 / 周期 < N）")
        adj = gt.get("adjacentMae", [])
        if not (isinstance(adj, list) and len(adj) == n_samples - 1):
            raise GtError(f"帧 {i}: gt.adjacentMae 读数缺失/长度错")
        if max(float(v) for v in adj) <= 0.0 or (min_adj > 0.0 and max(float(v) for v in adj) < min_adj):
            raise GtError(f"帧 {i}: GT 相邻帧差 max={max(float(v) for v in adj):.6g} "
                          f"低于地板 {min_adj:.6g} —— jitter 没开/没生效（单帧图不是 GT）")
        # 样本状态：全部等于该帧 stateHash，且 stepIndex/simHash/相机都一致
        sstates = gt.get("sampleStates", [])
        if not isinstance(sstates, list) or len(sstates) != n_samples:
            raise GtError(f"帧 {i}: gt.sampleStates 条数 ≠ {n_samples}")
        for k, sst in enumerate(sstates):
            sh = state_hash(sst)
            if sh != fr["stateHash"]:
                raise GtError(f"帧 {i}: GT 样本 {k} 状态哈希 {sh[:12]}… ≠ LR {fr['stateHash'][:12]}…"
                              "（错配对 / 状态不一致）")
            if int(sst.get("stepIndex", -1)) != int(fr["stepIndex"]):
                raise GtError(f"帧 {i}: GT 样本 {k} stepIndex {sst.get('stepIndex')} ≠ "
                              f"{fr['stepIndex']}")
            if sst.get("simHash") != fr["simHash"]:
                raise GtError(f"帧 {i}: GT 样本 {k} simHash 不一致（状态不一致）")
    # 汇总
    info = {
        "schema": man.get("schema"),
        "name": man.get("name"),
        "frames": len(frames),
        "warmup": warmup,
        "window": window,
        "n_gt": n_samples,
        "render": list(render_sz),
        "output": list(out_sz),
        "render_scale": res.get("render_scale"),
        "rtgi_profile": gtprof.get("profile"),
        "first_step": frames[0]["stepIndex"],
        "last_step": frames[-1]["stepIndex"],
    }
    # 可选覆盖率校验（默认不跑 = 原有校验逐字不变、不依赖 imgqa 可执行文件）
    if coverage or max_sky_fraction is not None:
        cov = seq_coverage_via_imgqa(seq, max_sky_fraction)
        info["coverage"] = cov["summary"]
        if max_sky_fraction is not None and cov["flagged"]:
            details = ", ".join(
                f"#{i} sky={cov['frames'].get(i, float('nan')):.4f}" for i in cov["flagged"])
            raise GtError(f"覆盖率不足：{len(cov['flagged'])} 帧超过 "
                          f"--max-sky-fraction {max_sky_fraction}（{details}）")
    return info


# ── selftest（离线正反锚）─────────────────────────────────────────────────────
def _fake_graphs() -> tuple[dict, dict]:
    lr = {
        "passes": ["geometry", "light", "ao", "velocity", "ao_apply", "upscale_prepare_inputs",
                   "upscale_luma_pyramid", "upscale_shading_change_pyramid",
                   "upscale_shading_change", "upscale_prepare_reactivity",
                   "upscale_luma_instability", "upscale_accumulate_sharpen", "upscale_rcas",
                   "tonemap"],
        "attachments": [
            {"name": n, "reserved": False}
            for n in ("swapchain", "depth", "scene_hdr", "ao", "ao_applied", "velocity",
                      "gbuffer_position", "gbuffer_normal")],
        "active_attachments": ["swapchain", "depth", "scene_hdr", "ao", "ao_applied",
                               "velocity", "gbuffer_position", "gbuffer_normal"],
        "fsr": {"gateOpen": True, "usable": True, "jitterWired": True, "jitterPhase": 8,
                "temporalEffective": True},
    }
    gt = {
        "passes": ["geometry", "light", "restir_init", "restir_temporal", "restir_resolve",
                   "tonemap"],
        "attachments": [
            {"name": n, "reserved": False}
            for n in ("swapchain", "depth", "scene_hdr", "ao")],
        "active_attachments": ["swapchain", "depth", "scene_hdr", "ao"],
        "fsr": {"gateOpen": False, "usable": False, "jitterWired": False, "jitterPhase": 0,
                "temporalEffective": False},
    }
    return lr, gt


def _make_synthetic_dataset(root: Path) -> Path:
    """造一份 4x4 的合法最小序列（正锚）；后续负锚逐项改坏它。"""
    seq = root / "seq"
    warmup, window, n, w, h = 8, 2, 3, 4, 4
    lr_g, gt_g = _fake_graphs()
    gt_profile_req = dict(gts.RTGI_PROFILES[GT_RTGI_PROFILE])
    log_actual = {"restir_candidates": 4, "restir_history": 0, "restir_spatial": False,
                  "restir_spatial_samples": 2, "restir_spatial_radius": 32.0,
                  "denoise_shape": False, "denoise_split_tail": False}
    frames = []
    half_vals = struct.pack("<64e", *([0.5] * 64))
    color_bytes = gts.encode_raw(w, h, "rgba16_sfloat", half_vals)
    depth_bytes = gts.encode_raw(w, h, "d32_sfloat", struct.pack("<16f", *([0.25] * 16)))
    gt_bytes = gts.encode_raw(w, h, "rgba32_sfloat", struct.pack("<64f", *([0.5] * 64)))
    for idx in range(warmup + window):
        step = 64 + idx
        cam = {"mode": "fps", "position": [1.0, 2.0, 3.0],
               "target": [0.0, 0.0, 0.0], "up": [0.0, 1.0, 0.0],
               "yawDegrees": 10.0 + idx * 0.1, "pitchDegrees": -5.0,
               "fovDegrees": 45.0}
        state = {"stepIndex": step, "simHash": f"{0x1000 + idx:016x}",
                 "camera": cam, "exposure": 1.0, "near": 0.1, "far": 100.0}
        sh = state_hash(state)
        fdir = seq / "frames" / f"{idx:04d}"
        (fdir / "inputs").mkdir(parents=True)
        (fdir / "gt").mkdir(parents=True)
        files = {}
        for name, fmt in (("color", "rgba16_sfloat"), ("scene_hdr", "rgba16_sfloat"),
                          ("velocity", "rgba16_sfloat")):
            p = fdir / "inputs" / f"{name}.bin"
            p.write_bytes(gts.encode_raw(w, h, fmt, half_vals))
            files[name] = {"file": f"frames/{idx:04d}/inputs/{name}.bin",
                           "attachment": {"color": "ao_applied", "scene_hdr": "scene_hdr",
                                          "velocity": "velocity"}[name],
                           "format": fmt, "width": w, "height": h,
                           "sha256": sha256_file(p)}
        p = fdir / "inputs" / "depth.bin"
        p.write_bytes(depth_bytes)
        files["depth"] = {"file": f"frames/{idx:04d}/inputs/depth.bin", "attachment": "depth",
                          "format": "d32_sfloat", "width": w, "height": h,
                          "sha256": sha256_file(p)}
        gp = fdir / "gt" / "gt_scene_hdr.bin"
        gp.write_bytes(gt_bytes)
        gjp = [[0.125 * (k + 1), -0.125 * ((k + 1) % 2)] for k in range(n)]
        gt_frames = list(range(100 + idx * n, 100 + idx * n + n))
        lr_jp = [0.125 * ((idx % 4) + 1), -0.0625]
        frames.append({
            "idx": idx,
            "phase": "warmup" if idx < warmup else "window",
            "stepIndex": step,
            "simHash": state["simHash"],
            "stateHash": sh,
            "state": state,
            "inputs": files,
            "lr": {"frame": 64 + idx, "jitterPx": lr_jp,
                   "contentShiftPx": [lr_jp[0], -lr_jp[1]],
                   "jitterPhase": (idx % 8) + 1, "jitterPeriod": 8,
                   "exposure": 1.0, "frameTimeDeltaMs": 1000.0 / 60.0,
                   "renderOrigin": [1.0, 2.0, 3.0], "viewProjection": {"jitterPx": lr_jp}},
            "gt": {"file": f"frames/{idx:04d}/gt/gt_scene_hdr.bin",
                   "format": "rgba32_sfloat", "width": w, "height": h,
                   "sha256": sha256_file(gp), "frameNumbers": gt_frames,
                   "jitterPx": gjp, "samples": n,
                   "adjacentMae": [0.01, 0.011], "meanAbsAdjacent": 0.0105,
                   "maxAbsAdjacent": 0.011,
                   "sampleStates": [copy_state(state) for _ in range(n)]},
        })
    manifest = {
        "schema": SCHEMA,
        "name": "selftest",
        "created_utc": "2026-12-31T00:00:00Z",
        "hostname": "selftest",
        "git_commit": "selftest",
        "preset": "bistro_camera",
        "description": "selftest synthetic",
        "seed": 0,
        "scene_profile": "bistro_exterior",
        "config_base": "configs",
        "motion": {"camera": {"frame_yaw": "0.00349066"}, "scene": {}, "animation": {},
                   "expect": "camera"},
        "timing": {"warmup": warmup, "window": window, "total_frames": warmup + window,
                   "fixed_hz": 60, "dtSeconds": 1.0 / 60.0,
                   "frameTimeDeltaMs": 1000.0 / 60.0, "sim_mode": "deterministic"},
        "resolution": {"output": [w, h], "upscale": [w, h], "render": [w, h],
                       "render_scale": 1.0, "gt_render_scale": 1.0, "gt_render": [w, h]},
        "frame_range": {"lr_frame_numbers": [64 + i for i in range(warmup + window)],
                        "first_step_index": 64, "last_step_index": 64 + warmup + window - 1,
                        "start_frame": 64},
        "jitter": {"gt": {"kind": "taa.jitter_only_period", "attachment": "scene_hdr",
                          "period": 64, "samples_per_state": n, "min_adjacent_mae": 1e-3},
                   "lr": {"kind": "fsr_jitter", "period": 8, "frameIdOffset": -1}},
        "rtgi": {"gt": {"profile": GT_RTGI_PROFILE, "requested": gt_profile_req,
                        "actual_from_log": log_actual, "graph_checked": True,
                        "log_profile_checked": True},
                 "lr": {"profile": "delivery_default", "graph_checked": True}},
        "formats": {"container": "KDXRAW01"},
        "state_hash": {"algorithm": "sha256"},
        "graph": {"lr": lr_g, "gt": gt_g},
        "frames": frames,
        "readings": {"velocity": {"first": {"nonzeroPixels": 0, "maxSpeedPx": 0.0},
                                  "last": {"nonzeroPixels": 0, "maxSpeedPx": 0.0}},
                     "timing": {"total_seconds": 0.0, "assemble_seconds": 0.0},
                     "total_bytes": 0},
        "engine_logs": {"lr": "engine_lr.log", "gt": "engine_gt.log"},
        "engine_errors": 0,
    }
    (seq / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                                       encoding="utf-8")
    return seq


def copy_state(st: dict) -> dict:
    return json.loads(json.dumps(st))


def _expect_fail(fn, needle: str, tag: str) -> None:
    try:
        fn()
    except GtError as exc:
        if needle and needle not in str(exc):
            raise GtError(f"selftest 反锚 {tag} 报错文案不含 {needle!r}：{exc}") from exc
        return
    raise GtError(f"selftest 反锚 {tag}: 没有被校验器检出")


def selftest() -> int:
    with tempfile.TemporaryDirectory(prefix="gt_dyn_selftest_") as td:
        root = Path(td)
        seq = _make_synthetic_dataset(root)
        validate_seq(seq)  # 正锚
        base = json.loads((seq / "manifest.json").read_text(encoding="utf-8"))

        def fresh(tag: str) -> Path:
            d = root / tag
            shutil.copytree(seq, d)
            return d

        # 1) 缺文件
        d = fresh("missing")
        (d / "frames/0000/inputs/depth.bin").unlink()
        _expect_fail(lambda: validate_seq(d), "缺文件", "缺帧文件")
        # 2) sha 不符
        d = fresh("sha")
        p = d / "frames/0000/gt/gt_scene_hdr.bin"
        b = bytearray(p.read_bytes())
        b[-1] ^= 1
        p.write_bytes(b)
        _expect_fail(lambda: validate_seq(d), "sha256", "sha 不符")
        # 3) 错尺寸（容器头改宽度；manifest 记录不变）
        d = fresh("size")
        p = d / "frames/0000/inputs/color.bin"
        b = bytearray(p.read_bytes())
        struct.pack_into("<I", b, 8, 5)
        p.write_bytes(b)
        m = json.loads((d / "manifest.json").read_text())
        m["frames"][0]["inputs"]["color"]["sha256"] = sha256_file(p)
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "尺寸", "错尺寸")
        # 4) 非有限（NaN half；更新 sha 让它走到非有限检查）
        d = fresh("nan")
        p = d / "frames/0000/inputs/scene_hdr.bin"
        b = bytearray(p.read_bytes())
        struct.pack_into("<H", b, 64, 0x7E00)  # half NaN
        p.write_bytes(b)
        m = json.loads((d / "manifest.json").read_text())
        m["frames"][0]["inputs"]["scene_hdr"]["sha256"] = sha256_file(p)
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "非有限", "非有限")
        # 5) 帧不连续
        d = fresh("gap")
        m = json.loads((d / "manifest.json").read_text())
        m["frames"] = m["frames"][:-1]
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "缺帧", "缺帧/不连续")
        # 6) 状态不一致（GT 样本相机偏一格）
        d = fresh("state")
        m = json.loads((d / "manifest.json").read_text())
        m["frames"][0]["gt"]["sampleStates"][0]["camera"]["yawDegrees"] += 1.0
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "状态", "GT 样本状态不一致")
        # 7) 错配对（LR 帧 0 的状态改了/GT 样本仍是旧状态）
        d = fresh("pair")
        m = json.loads((d / "manifest.json").read_text())
        f0 = m["frames"][0]
        f0["state"]["camera"]["yawDegrees"] += 1.0
        f0["stateHash"] = state_hash(f0["state"])
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "状态哈希", "错帧配对")
        # 8) 关抖动（GT jitterPx 全零 / adjacent 0）
        d = fresh("jitter")
        m = json.loads((d / "manifest.json").read_text())
        m["frames"][0]["gt"]["jitterPx"] = [[0.0, 0.0]] * 3
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "jitter", "关抖动")
        d = fresh("jitter2")
        m = json.loads((d / "manifest.json").read_text())
        m["frames"][0]["gt"]["adjacentMae"] = [0.0, 0.0]
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "jitter", "jitter 无差异")
        # 9) 混时域（GT 图里加 TAA pass / 附件 active）
        d = fresh("temporal")
        m = json.loads((d / "manifest.json").read_text())
        m["graph"]["gt"]["passes"].append("taa")
        m["graph"]["gt"]["attachments"].append({"name": "taa_out", "reserved": False})
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "aa=off", "混时域 pass")
        # 10) 错误分辨率（manifest 声称 render 尺寸 ≠ 文件）
        d = fresh("wrongres")
        m = json.loads((d / "manifest.json").read_text())
        m["resolution"]["render"] = [8, 4]
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "尺寸", "错误分辨率")
        # 11) LR 缺 depth
        d = fresh("nodepth")
        m = json.loads((d / "manifest.json").read_text())
        del m["frames"][0]["inputs"]["depth"]
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "缺", "LR 缺输入附件")
        # 12) 错误 RTGI profile
        d = fresh("profile")
        m = json.loads((d / "manifest.json").read_text())
        m["rtgi"]["gt"]["profile"] = "delivery_1a"
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "profile", "错误 RTGI profile")
        # 13) 错误 frameTimeDelta（墙钟混入）
        d = fresh("fdt")
        m = json.loads((d / "manifest.json").read_text())
        m["frames"][0]["lr"]["frameTimeDeltaMs"] = 3.14159
        (d / "manifest.json").write_text(json.dumps(m))
        _expect_fail(lambda: validate_seq(d), "frameTimeDeltaMs", "非固定 dt")
    print("[gt-dyn] selftest PASS（identity 正锚 + 缺文件/sha/错尺寸/非有限/缺帧/状态不一致/"
          "错配对/关抖动/混时域/错误分辨率/缺输入/错误profile/非固定dt 反锚）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="动态配对序列生成/校验（dev-only，阶段 1B）")
    sub = ap.add_subparsers(dest="cmd")
    g = sub.add_parser("generate", help="起 LR/GT 两进程采集动态配对序列")
    g.add_argument("--preset", default="bistro_camera", choices=sorted(PRESETS),
                   help="内置场景/运动预设（默认 bistro_camera）")
    g.add_argument("--name", default=None, help="序列名（默认 = preset）")
    g.add_argument("--out", default=None, help="输出目录（默认 build/gt_dataset/<name>）")
    g.add_argument("--config-base", default=str(ROOT / "configs"))
    g.add_argument("--scene-profile", default=None, help="覆写场景档名")
    g.add_argument("--warmup", type=int, default=8, help="warmup 帧数（8–16）")
    g.add_argument("--window", type=int, default=4, help="训练窗口帧数")
    g.add_argument("--n-gt", type=int, default=8, help="每状态 GT jitter 样本数 N")
    g.add_argument("--jitter-period", type=int, default=64,
                   help="GT taa.jitter_only_period（≥ N；0 = 关，用于反锚）")
    g.add_argument("--size", default="320x180", help="输出/上屏分辨率 WxH")
    g.add_argument("--render-scale", type=float, default=1.0,
                   help="LR render_scale（0.25..1.0；GT 参考恒 1.0）")
    g.add_argument("--start-frame", type=int, default=None,
                   help="绝对帧锚（默认取 preset.start_frame ?? 64）")
    g.add_argument("--fixed-hz", type=int, default=60)
    g.add_argument("--seed", type=int, default=1, help="轨迹 seed（当前程序化轨迹确定性，记录用）")
    g.add_argument("--gt-rtgi-profile", default=GT_RTGI_PROFILE, choices=sorted(gts.RTGI_PROFILES))
    g.add_argument("--min-adjacent-mae", type=float, default=1e-3)
    g.add_argument("--camera-yaw", type=float, default=None, help="覆写 camera.lua frame_yaw")
    g.add_argument("--camera-dolly", type=float, default=None, help="覆写 camera.lua frame_dolly")
    g.add_argument("--camera-dolly-amplitude", type=float, default=None)
    g.add_argument("--camera-dolly-period", type=float, default=16.0)
    g.add_argument("--timeout", type=int, default=180)
    v = sub.add_parser("validate", help="校验已落盘序列（fail-fast）")
    v.add_argument("seq")
    v.add_argument("--json", action="store_true", help="打印 JSON 摘要")
    v.add_argument("--coverage", action="store_true",
                   help="附加 depth 天空占比/有效几何覆盖率读数（调 imgqa seq-metrics；默认不跑）")
    v.add_argument("--max-sky-fraction", type=float, default=None,
                   help="可选覆盖率筛选：任一帧 skyFraction >= 此值即 fail-fast（如 0.95；"
                        "默认不启用 = 不误伤合理天空背景）")
    sub.add_parser("selftest", help="离线正反锚")
    args = ap.parse_args()
    try:
        if args.cmd == "selftest":
            return selftest()
        if args.cmd == "validate":
            info = validate_seq(Path(args.seq), max_sky_fraction=args.max_sky_fraction,
                                coverage=args.coverage)
            if args.json:
                print(json.dumps(info, ensure_ascii=False, indent=2))
            else:
                print(f"[gt-dyn] validate PASS: {info['name']} frames={info['frames']} "
                      f"(warmup={info['warmup']} window={info['window']}) n_gt={info['n_gt']} "
                      f"render={info['render']} output={info['output']} "
                      f"profile={info['rtgi_profile']} steps={info['first_step']}..{info['last_step']}")
                cov = info.get("coverage")
                if cov is not None:
                    print(f"[gt-dyn]   coverage: meanSky={cov.get('meanSkyFraction', 0.0):.4f} "
                          f"maxSky={cov.get('maxSkyFraction', 0.0):.4f} "
                          f"minGeometry={cov.get('minGeometryFraction', 0.0):.4f} "
                          f"flagged={cov.get('flaggedFrames', [])}")
            return 0
        if args.cmd in (None, "generate"):
            if args.cmd is None:
                args = ap.parse_args(["generate"] + sys.argv[1:])
            return generate(args)
        raise GtError(f"未知子命令 {args.cmd}")
    except GtError as exc:
        print(f"[gt-dyn] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
