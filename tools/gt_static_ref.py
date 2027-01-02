#!/usr/bin/env python3
"""静态参考 GT 生成（dev-only，阶段 1A）。

参考口径（docs/上采样可微训练_规范.md §3.1 / 阶段 1A）：
  · 同一渲染器 / 同一 shading / 同一后处理；`aa=off` + 亚像素 jitter 开；
  · 冻结场景状态、固定机位、输出分辨率（`render_scale=1.0` 档）；
  · 连续 N 帧子像素抖动样本 → **线性 HDR（tonemap 前）** 逐像素浮点均值（`scene_hdr`）；
  · 确定性：同配置两跑一致；N 可配（16/32/64；ceil 由 `--n` 定）。

为什么需要 `taa.jitter_only_period`（本刀新增的 dev-only 键）：
  现行引擎只有 TAA/FSR 两档会注入投影抖动，`aa=off` 下投影不抖 ⟹ 拿不到
  「固定/分层样本覆盖整个像素足迹」的参考。`taa.jitter_only_period = P`（默认 0 = 关 =
  交付逐位不变）让 aa=off 也按 Halton(2,3) 注入 ±0.5px 抖动、周期 P（≥ N 才不重复样本）。
  它不申报给任何时域滤波器，也不改 aa 三态。

抓取路径：
  `/readback {"attachments":["scene_hdr"], "frames":N, "start_frame":F}`（本刀给 `/readback`
  补的 dev-only 多帧循环字段，缺省 1 = 原单帧行为逐字不变）。每帧写到
  `<raw>/f<帧号>/`，每帧一份 manifest（含相机/渲染原点/帧号/simHash）+ 固定三项
  `ao/gbuffer_position/gbuffer_normal` 与 `scene_hdr` 的 `KDXRAW01` .bin。
  工具只读 `scene_hdr`；其余附件是 `/readback` 固定前三项契约（保留以便对账）。

产物（默认 `build/gt_dataset/static_ref/<name>/`，不入 git）：
  `gt_scene_hdr.bin`   KDXRAW01 `rgba32_sfloat`，逐像素线性 HDR 均值
  `readings.json`      N vs 2N 收敛读数 + 逐帧统计 + sha256
  `manifest.json`      参考口径 / 配置 / 帧号 / 尺寸 / 逐帧 manifest 路径 / 引擎日志
  `raw/`               引擎原始落盘（`f<帧号>/manifest.json` + `.bin`/`.png`）
  `engine.log`         引擎 stdout+stderr（error 行计入判据）

fail-fast：缺帧 / 帧号不连续 / 相机或渲染原点变化 / 尺寸不符 / 非有限值 / 采样无差异
（jitter 关）/ 图里有 TAA 或 FSR 附件 / 附件名不是 `scene_hdr` —— 都直接非零退出并点名。

参考渲染 profile（`--rtgi-profile` + 逐键覆写；只改 staging runtime.lua，不碰交付 `configs/`）：
  交付默认 / 现 1A 基线 = `delivery_1a`（denoise_shape=true、split_tail=true、K=1、history=8、
  spatial=false）。控制变量实验用的 state-only / 去噪尾 / 历史 / K / spatial 各档见
  `RTGI_PROFILES`；默认 profile 保持 `delivery_1a`（现有 1A 默认行为不动），GT 推荐档由实测
  决定并在 manifest/readings 记下**请求值 + 引擎日志回声值 + 图形态实际值**。
  fail-fast：K ∉ 1..8 / history ∉ 0..20 / spatial_samples ∉ 1..8 / radius ≤ 0 /
  split_tail=true 而 denoise_shape=false（图侧 `requiresFeatures` 会拒启动）/ staging 缺键 /
  图里出现与 profile 不符的 pass 或附件 / 引擎日志回声与请求值不一致 —— 都直接非零退出并点名。

子命令：
  generate  起引擎、连拍 N 帧、算均值与收敛读数、写产物（默认）
  selftest  纯离线正反锚（identity=0、收敛下降、少样本变差、jitter 关被检出、
            TAA/错附件被检出、缺帧/错尺寸/非有限 fail-fast、profile 域/蕴含/缺键/
            图形态误配/日志回声一致性）

只读/编辑 `build/`；不碰仓库 configs 副本（staging 在 `build/kdx/.gt_ref_staging/`）。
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
STAGING = BUILD_KDX / ".gt_ref_staging"
EXE_NAME = "kdx"
sys.path.insert(0, str(ROOT / "tools"))
import smoke  # noqa: E402  （复用 patch_lua / rpc / single_instance_or_die 等既有护栏）
import regress  # noqa: E402  （复用 _rpc / _wait_rpc）


class GtError(RuntimeError):
    """工具判据失败（fail-fast；消息必须点名是哪一条口径破了）。"""


# ── RTGI 参考 profile（staging runtime.lua 覆写；交付默认 configs/ 逐字不动）────
# 键名 = configs/runtime.lua 的 `rtgi` 块；写值用 lua 字面量字符串（bool 小写）。
# 默认 profile = `delivery_1a` = 阶段 1A 工具原行为（不改交付默认，也不把默认硬切到未经
# 证据支持的档）。控制变量实验走 `--rtgi-profile` / 逐键覆写。
RTGI_PROFILE_KEYS = (
    "rtgi.restir_candidates",
    "rtgi.restir_history",
    "rtgi.restir_spatial",
    "rtgi.restir_spatial_samples",
    "rtgi.restir_spatial_radius",
    "rtgi.denoise_shape",
    "rtgi.denoise_split_tail",
)
RTGI_PROFILES: dict[str, dict[str, object]] = {
    # 交付默认 / 现 1A 基线：denoise 形状去噪尾（含 temporal）+ K=1 + history=8。
    "delivery_1a": {
        "rtgi.restir_candidates": 1, "rtgi.restir_history": 8,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": True,
        "rtgi.denoise_split_tail": True,
    },
    # 关去噪形状尾（保留旧 à-trous 空间尾 + upsample），K=1 / history=8（隔离去噪尾）。
    "no_denoise_k1_h8": {
        "rtgi.restir_candidates": 1, "rtgi.restir_history": 8,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    # state-only 基线（K=1 / history=0 / 无 spatial / 关去噪形状尾）。
    "state_only_k1": {
        "rtgi.restir_candidates": 1, "rtgi.restir_history": 0,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    "state_only_k2": {
        "rtgi.restir_candidates": 2, "rtgi.restir_history": 0,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    "state_only_k4": {
        "rtgi.restir_candidates": 4, "rtgi.restir_history": 0,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    "state_only_k8": {
        "rtgi.restir_candidates": 8, "rtgi.restir_history": 0,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    "state_only_k8_spatial": {
        "rtgi.restir_candidates": 8, "rtgi.restir_history": 0,
        "rtgi.restir_spatial": True, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    # ReSTIR temporal reuse 留着（history=8），关去噪形状尾；对照组。
    "reuse_k1_h8": {
        "rtgi.restir_candidates": 1, "rtgi.restir_history": 8,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    "reuse_k8_h8": {
        "rtgi.restir_candidates": 8, "rtgi.restir_history": 8,
        "rtgi.restir_spatial": False, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
    "reuse_k8_h8_spatial": {
        "rtgi.restir_candidates": 8, "rtgi.restir_history": 8,
        "rtgi.restir_spatial": True, "rtgi.restir_spatial_samples": 2,
        "rtgi.restir_spatial_radius": 32.0, "rtgi.denoise_shape": False,
        "rtgi.denoise_split_tail": False,
    },
}
DEFAULT_RTGI_PROFILE = "delivery_1a"
_RTGI_BOOL_KEYS = {"rtgi.restir_spatial", "rtgi.denoise_shape", "rtgi.denoise_split_tail"}
_RTGI_INT_KEYS = {"rtgi.restir_candidates", "rtgi.restir_history",
                  "rtgi.restir_spatial_samples"}
_RTGI_FLOAT_KEYS = {"rtgi.restir_spatial_radius"}
DENOISE_PASS_NAMES = {
    "rtgi_denoise_pack", "rtgi_denoise_temporal", "rtgi_denoise_unpack",
    "rtgi_denoise_commit", "rtgi_denoise_commit2", "rtgi_denoise_commit_len",
    "rtgi_denoise_commit_fast", "rtgi_denoise_commit_guides1",
}
DENOISE_ATTACHMENT_NAMES = {
    "rtgi_denoise_radiance", "rtgi_denoise_diffuse", "rtgi_denoise_guides0",
    "rtgi_denoise_guides1", "rtgi_denoise_motion", "rtgi_denoise_accum",
    "rtgi_denoise_hist", "rtgi_denoise_accum2", "rtgi_denoise_hist2",
    "rtgi_denoise_len", "rtgi_denoise_hist_len", "rtgi_denoise_fast",
    "rtgi_denoise_hist_fast", "rtgi_denoise_guides1_hist", "rtgi_hitdist",
}
SPLIT_TAIL_ATTACHMENT_NAMES = {"rtgi_fixed_variance", "rtgi_denoise_viewz"}


def validate_rtgi_params(params: dict[str, object]) -> None:
    """profile 合法域 + 蕴含判据（唯一折点；非法当场点名，不夹取/不静默回落）。"""
    missing = [k for k in RTGI_PROFILE_KEYS if k not in params]
    if missing:
        raise GtError(f"rtgi profile 缺键 {missing}（须七枚齐全：{list(RTGI_PROFILE_KEYS)}）")
    k = params["rtgi.restir_candidates"]
    if not isinstance(k, int) or isinstance(k, bool) or not (1 <= k <= 8):
        raise GtError(f"rtgi.restir_candidates={k!r} 越界（合法域 1..8；引擎消费点拒启动）")
    h = params["rtgi.restir_history"]
    if not isinstance(h, int) or isinstance(h, bool) or not (0 <= h <= 20):
        raise GtError(f"rtgi.restir_history={h!r} 越界（合法域 0..20；0=历史权重归零）")
    for key in _RTGI_BOOL_KEYS:
        if not isinstance(params[key], bool):
            raise GtError(f"{key}={params[key]!r} 不是 bool")
    ns = params["rtgi.restir_spatial_samples"]
    if not isinstance(ns, int) or isinstance(ns, bool) or not (1 <= ns <= 8):
        raise GtError(f"rtgi.restir_spatial_samples={ns!r} 越界（合法域 1..8）")
    rad = params["rtgi.restir_spatial_radius"]
    if isinstance(rad, bool) or not isinstance(rad, (int, float)) or not (rad > 0) \
            or not math.isfinite(float(rad)):
        raise GtError(f"rtgi.restir_spatial_radius={rad!r} 越界（合法域 > 0 且有限）")
    if params["rtgi.denoise_split_tail"] and not params["rtgi.denoise_shape"]:
        raise GtError(
            "rtgi.denoise_split_tail=true 而 rtgi.denoise_shape=false：图侧 "
            "`rtgi.denoise_split_tail` 的 requiresFeatures 含 `rtgi.denoise_shape` ⇒ 启动被拒；"
            "关 denoise_shape 时须同时写 denoise_split_tail=false（旧 à-trous 空间尾不读它）")


def resolve_rtgi_params(profile: str, overrides: dict[str, object] | None = None) -> dict[str, object]:
    """`profile` 基线 + 逐键覆写 → 有效值；未知 profile / 未知键 / 非法域都 fail-fast。"""
    if profile not in RTGI_PROFILES:
        raise GtError(f"未知 rtgi profile {profile!r}（可用：{sorted(RTGI_PROFILES)}）")
    params = dict(RTGI_PROFILES[profile])
    for key, val in (overrides or {}).items():
        if val is None:
            continue
        if key not in RTGI_PROFILE_KEYS:
            raise GtError(f"未知 rtgi profile 覆写键 {key!r}（只准 {list(RTGI_PROFILE_KEYS)}）")
        params[key] = val
    validate_rtgi_params(params)
    return params


def lua_literal(value: object) -> str:
    """profile 值 → configs/runtime.lua 字面量（bool 小写，float 保留小数点）。"""
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        if not math.isfinite(value):
            raise GtError(f"lua_literal: 非有限浮点 {value!r}")
        return repr(value)
    raise GtError(f"lua_literal: 不支持的值类型 {value!r}")


def stage_rtgi_params(runtime_lua: Path, params: dict[str, object]) -> None:
    """把七枚 rtgi 键逐枚写进 staging runtime.lua；缺键/多次命中当场 GtError 点名。"""
    validate_rtgi_params(params)
    for key in RTGI_PROFILE_KEYS:
        text = runtime_lua.read_text(encoding="utf-8")
        try:
            hit = smoke._locate_lua_key(runtime_lua, text, key, missing_ok=True)
        except SystemExit as exc:  # smoke.fail 用 exit(1)；转成工具判据错误
            raise GtError(f"{runtime_lua}: 定位 {key} 失败（多次命中/格式坏）") from exc
        if hit is None:
            raise GtError(
                f"{runtime_lua}: 缺键 {key}（staging runtime.lua 必须带 rtgi 块七枚键；"
                "缺键 = 引擎静默回落默认，GT profile 不成立）")
        try:
            smoke.patch_lua(runtime_lua, key, lua_literal(params[key]))
        except SystemExit as exc:
            raise GtError(f"{runtime_lua}: 写 {key}={lua_literal(params[key])} 失败") from exc


# ── KDXRAW01 容器（kdx/base/core/raw_image.cppm 的同一份头布局）──────────────────
RAW_HEADER_BYTES = 64
RAW_MAGIC = b"KDXRAW01"
RAW_FORMAT_BPP = {
    "r8_unorm": 1, "rg16_snorm": 4, "rg16_sfloat": 4, "r16_sfloat": 2,
    "r16_snorm": 2, "rgba32_sfloat": 16, "rgba16_sfloat": 8,
    "rgba8_srgb": 4, "rgba8_unorm": 4,
    # 阶段 1B 动态序列：主深度 D32_SFLOAT（原始 4B/px；容器层只搬字节，语义由附件名 depth 钉）。
    "d32_sfloat": 4,
}


def encode_raw(width: int, height: int, format_tag: str, payload: bytes) -> bytes:
    """按 raw_image.cppm 的头布局编码（工具侧只写 rgba32_sfloat GT 均值）。"""
    bpp = RAW_FORMAT_BPP.get(format_tag)
    if bpp is None:
        raise GtError(f"encode_raw: 未知格式 {format_tag!r}")
    if len(format_tag) >= 24:
        raise GtError("encode_raw: format tag 必须 < 24 字节")
    expected = width * height * bpp
    if len(payload) != expected:
        raise GtError(f"encode_raw: payload {len(payload)} != {expected}")
    tag = format_tag.encode("ascii")
    header = struct.pack("<8sIIII24sQQ", RAW_MAGIC, width, height, bpp, len(tag),
                         tag + b"\0" * (24 - len(tag)), expected, 0)
    assert len(header) == RAW_HEADER_BYTES
    return header + payload


def parse_raw(path: Path) -> tuple[dict, bytes]:
    """读并逐字段校验 KDXRAW01（不信任磁盘内容）。返回 (元数据, payload)。"""
    data = path.read_bytes()
    if len(data) < RAW_HEADER_BYTES:
        raise GtError(f"{path}: 小于 64B 容器头（{len(data)}B）")
    magic, width, height, bpp, tag_len, tag_raw, payload_bytes, reserved = \
        struct.unpack_from("<8sIIII24sQQ", data, 0)
    if magic != RAW_MAGIC:
        raise GtError(f"{path}: magic 不是 KDXRAW01（{magic!r}）")
    if tag_len >= 24 or tag_raw[tag_len:tag_len + 1] != b"\0":
        raise GtError(f"{path}: formatTagLen/终止符非法（len={tag_len}）")
    format_tag = tag_raw[:tag_len].decode("ascii", "replace")
    if bpp != RAW_FORMAT_BPP.get(format_tag):
        raise GtError(f"{path}: bpp {bpp} 与格式 {format_tag!r} 不符")
    expected = width * height * bpp
    if reserved != 0 or payload_bytes != expected:
        raise GtError(f"{path}: 头字段不自洽（payload={payload_bytes} expected={expected}）")
    if len(data) - RAW_HEADER_BYTES != payload_bytes:
        raise GtError(f"{path}: 文件长度与 payloadBytes 不符")
    meta = {"width": width, "height": height, "bytesPerPixel": bpp,
            "formatTag": format_tag, "payloadBytes": payload_bytes}
    return meta, data[RAW_HEADER_BYTES:]


def _half_lut() -> list[float]:
    """half(uint16 bit pattern) → float 的 65536 项查找表（确定性、纯 stdlib）。"""
    lut = [0.0] * 65536
    for h in range(65536):
        sign = (h >> 15) & 1
        exp = (h >> 10) & 0x1F
        mant = h & 0x3FF
        if exp == 0:
            v = (mant / 1024.0) * (2.0 ** -14)
        elif exp == 31:
            v = math.inf if mant == 0 else math.nan
        else:
            v = (1.0 + mant / 1024.0) * (2.0 ** (exp - 15))
        lut[h] = -v if sign else v
    return lut


HALF_LUT = _half_lut()


def decode_rgba16f(payload: bytes, path: Path) -> array.array:
    """RGBA16F payload → array('f')；发现 NaN/Inf 当场 fail-fast（点名首个位置）。"""
    if len(payload) % 8 != 0:
        raise GtError(f"{path}: rgba16_sfloat payload 长度 {len(payload)} 不是 8B 的整数倍")
    bits = array.array("H")
    bits.frombytes(payload)
    if sys.byteorder != "little":
        bits.byteswap()
    # 先扫非有限值（指数全 1 = Inf/NaN）；NaN 进均值会被静默吞掉，必须在这里响。
    nonfinite = 0
    first = -1
    for i, h in enumerate(bits):
        if ((h >> 10) & 0x1F) == 0x1F:
            nonfinite += 1
            if first < 0:
                first = i
    if nonfinite:
        p = first // 4
        raise GtError(
            f"{path}: 发现 {nonfinite} 个非有限值（首个 half 索引 {first} = 像素 "
            f"({p}) 分量 {first % 4}）——GT 参考不接受 NaN/Inf")
    return array.array("f", map(HALF_LUT.__getitem__, bits))


def read_scene_hdr_bin(frame_dir: Path, manifest: dict) -> tuple[array.array, int, int]:
    """从一帧的 manifest 找 scene_hdr，读 .bin 并解码。"""
    atts = manifest.get("attachments")
    if not isinstance(atts, list):
        raise GtError(f"{frame_dir}/manifest.json: 缺 attachments 数组")
    hit = [a for a in atts if isinstance(a, dict) and a.get("name") == "scene_hdr"]
    if len(hit) != 1:
        raise GtError(f"{frame_dir}: manifest 里 scene_hdr 条目数 {len(hit)}（须恰好 1）")
    entry = hit[0]
    if entry.get("format") != "rgba16_sfloat":
        raise GtError(f"{frame_dir}: scene_hdr 格式 {entry.get('format')!r} ≠ rgba16_sfloat")
    meta, payload = parse_raw(frame_dir / entry["file"])
    if meta["formatTag"] != "rgba16_sfloat":
        raise GtError(f"{frame_dir}: scene_hdr .bin 头格式 {meta['formatTag']!r}")
    vals = decode_rgba16f(payload, frame_dir / entry["file"])
    if len(vals) != meta["width"] * meta["height"] * 4:
        raise GtError(f"{frame_dir}: scene_hdr payload 元素数不符")
    return vals, meta["width"], meta["height"]


def validate_frozen_and_shape(manifests: list[dict], frames: list[int],
                              size: tuple[int, int] | None) -> None:
    """缺帧/不连续/尺寸/冻结状态（相机+渲染原点）的 fail-fast。"""
    if not manifests:
        raise GtError("没有帧产物")
    first = manifests[0]
    cam0 = first.get("camera")
    org0 = first.get("renderOrigin")
    if not isinstance(cam0, dict) or not isinstance(org0, list):
        raise GtError("manifest 缺 camera/renderOrigin（无法证明状态冻结）")
    for i, (man, fr) in enumerate(zip(manifests, frames)):
        if not isinstance(man.get("frame"), int) or man["frame"] != fr:
            raise GtError(f"帧 {i}: manifest.frame={man.get('frame')!r} ≠ 期望 {fr}（缺帧/错序）")
        if i > 0 and fr != frames[i - 1] + 1:
            raise GtError(f"帧号不连续：{frames[i - 1]} → {fr}（要求连续 N 帧）")
        if man.get("camera") != cam0:
            raise GtError(f"帧 {fr}: 相机与首帧不同（参考要求固定机位/冻结状态）")
        if man.get("renderOrigin") != org0:
            raise GtError(f"帧 {fr}: 渲染原点与首帧不同（状态不冻结）")
        if size is not None:
            pos = next((a for a in man.get("attachments", []) if a.get("name") == "scene_hdr"), {})
            if (pos.get("width"), pos.get("height")) != size:
                raise GtError(
                    f"帧 {fr}: scene_hdr 尺寸 {pos.get('width')}x{pos.get('height')} ≠ 期望 "
                    f"{size[0]}x{size[1]}（错尺寸）")


def mean_and_readings(vals_list: list[array.array], width: int, height: int,
                      prefixes: list[int]) -> tuple[array.array, dict, list[float]]:
    """逐像素 RGBA 浮点均值 + 前缀收敛读数 + 逐帧相邻差（jitter 在场性）。

    收敛读数只吃 RGB（alpha 不参与可见性判据）；均值落盘保留 4 通道。
    """
    n = width * height * 4
    acc = array.array("d", [0.0]) * n
    snaps: dict[int, array.array] = {}
    adjacent_mae: list[float] = []
    prev: array.array | None = None
    rng = range(n)
    for idx, vals in enumerate(vals_list, 1):
        for i in rng:
            acc[i] += vals[i]
        if prev is not None:
            s = 0.0
            for i in range(0, n, 4):
                s += abs(vals[i] - prev[i]) + abs(vals[i + 1] - prev[i + 1]) \
                    + abs(vals[i + 2] - prev[i + 2])
            adjacent_mae.append(s / (width * height * 3.0))
        prev = vals
        if idx in prefixes:
            snaps[idx] = array.array("f", [acc[i] / idx for i in rng])
    mean_vals = array.array("f", [acc[i] / len(vals_list) for i in rng])
    # 单帧（每帧，逐通道）对 N 帧均值的噪声底：同一 N 下跨臂可比；不含窗口平均的 1/√N 收益。
    sf_mae: list[float] = []
    for vals in vals_list:
        s = 0.0
        for i in range(0, n, 4):
            s += abs(vals[i] - mean_vals[i]) + abs(vals[i + 1] - mean_vals[i + 1]) \
                + abs(vals[i + 2] - mean_vals[i + 2])
        sf_mae.append(s / (width * height * 3.0))
    pairs = []
    for a in prefixes:
        b = a * 2
        if a in snaps and b in snaps:
            am, bm = snaps[a], snaps[b]
            s_abs = 0.0
            s_sq = 0.0
            mx = 0.0
            for i in range(0, n, 4):
                for c in (0, 1, 2):
                    d = abs(am[i + c] - bm[i + c])
                    s_abs += d
                    s_sq += d * d
                    if d > mx:
                        mx = d
            denom = width * height * 3.0
            pairs.append({"n": a, "n2": b, "mae": s_abs / denom,
                          "rms": math.sqrt(s_sq / denom), "max_abs": mx})
    readings = {
        "frames": len(vals_list),
        "size": [width, height],
        "mean_abs_adjacent": (sum(adjacent_mae) / len(adjacent_mae)) if adjacent_mae else 0.0,
        "max_abs_adjacent": max(adjacent_mae) if adjacent_mae else 0.0,
        "single_frame_vs_mean_mae": (sum(sf_mae) / len(sf_mae)) if sf_mae else 0.0,
        "single_frame_vs_mean_mae_max": max(sf_mae) if sf_mae else 0.0,
        "pairs": pairs,
    }
    return mean_vals, readings, adjacent_mae


def validate_jitter_active(adjacent_mae: list[float], floor: float = 0.0) -> None:
    """采样多样性守卫：相邻帧逐像素差 = 0（或低于 floor）⇒ 抖动没开（单帧图不是 GT）。

    为什么要有 floor 而不只查 ==0：默认场景里还有 RT 阴影/RTGI 的逐帧随机采样噪声，
    关抖动时相邻帧不逐位相同（实测 320x180 bistro：jitter 开 mean|Δ|=0.032 / 关 0.00025），
    只查 0 会把「关抖动」放过去。floor 是「抖动存在性地板」，按场景可调（`--min-adjacent-mae 0`
    关闭这条）；本仓 bistro 档默认 1e-3（约为关抖动噪声的 4×、开抖动信号的 1/30）。
    """
    if not adjacent_mae:
        raise GtError("只有 1 帧样本，无法做抖动均值（缺帧？）")
    top = max(adjacent_mae)
    if top == 0.0 or (floor > 0.0 and top < floor):
        raise GtError(
            f"jitter_inactive: 连续帧逐像素差 max={top:.6g}（地板 {floor:.6g}）—— 抖动没开或"
            "没生效（检查 taa.jitter_only_period / aa 档）；无抖动的单帧图不是参考 GT")


def validate_manifest_attachment(frame_dir: Path, manifest: dict) -> None:
    """GT 只接受 scene_hdr（tonemap 前线性 HDR）；混进 taa_out/其他附件当场拒。"""
    held = [a.get("name") for a in manifest.get("attachments", []) if isinstance(a, dict)]
    if "scene_hdr" not in held:
        raise GtError(f"{frame_dir}: 缺 scene_hdr 附件")
    if "taa_out" in held or "upscale_out" in held:
        raise GtError(
            f"{frame_dir}: 附件里出现 taa_out/upscale_out —— GT 参考必须取 tonemap 前成片 "
            "scene_hdr，不能混 TAA/FSR 输出")


def check_graph_not_temporal(state: dict, params: dict[str, object] | None = None) -> None:
    """结构闸：aa 档必须是 off（图里不得有活跃的 TAA/FSR 时域 pass 或非 reserved 附件）。

    注意：`taa_out`/`taa_hist` 在 base 图里是 **reserved 占位**（S4.5，常驻但无 pass 引用），
    所以只认「非 reserved」的附件与 pass 名单，不能拿附件名存在与否当门（会误杀出厂档）。

    给了 `params`（rtgi profile 有效值）时再核对图里**确实**是按该 profile 编译的：
    ReSTIR 生产段三/四条 pass 与 spatial 开关、denoise 形状尾（含 temporal）
    pass/附件与 denoise_shape、split_tail 两枚附件与合取 —— 任一不符当场点名。
    """
    caps = state.get("capabilities", {})
    atts = caps.get("attachments")
    if not isinstance(atts, list):
        raise GtError("/state capabilities.attachments 缺失（无法核对 aa 图形态）")
    active = {a.get("name") for a in atts if isinstance(a, dict) and not a.get("reserved")}
    bad_att = sorted(n for n in ("taa_out", "taa_hist", "upscale_out") if n in active)
    passes = caps.get("passes", [])
    pass_names = {p.get("name") for p in passes if isinstance(p, dict)}
    bad_pass = sorted(n for n in ("taa", "taa_commit", "upscale") if n in pass_names)
    fsr = state.get("fsr", {}) if isinstance(state.get("fsr"), dict) else {}
    if fsr.get("gateOpen") is True:
        bad_pass = sorted(set(bad_pass) | {"fsr.gateOpen"})
    if bad_att or bad_pass:
        raise GtError(
            "GT 参考要求 aa=off（不得混 TAA/FSR 时域滤波），但图里有活跃时域件："
            f"attachments={bad_att} passes={bad_pass}；请用 --aa off（默认）")
    all_names = {a.get("name") for a in atts if isinstance(a, dict)}
    if "scene_hdr" not in all_names:
        raise GtError("图里没有 scene_hdr（参考 G-buffer 图？）")
    if params is not None:
        check_graph_rtgi_profile(pass_names, active, params)


def check_graph_rtgi_profile(pass_names: set[str], active: set[str],
                             params: dict[str, object]) -> None:
    """核对 /state 能力段的图形态与 rtgi profile 有效值逐项一致（不符 = fail-fast）。"""
    need_core = ("restir_init", "restir_temporal", "restir_resolve")
    missing = [n for n in need_core if n not in pass_names]
    if missing:
        raise GtError(f"rtgi profile 要求 ReSTIR 生产段在图里，但缺 pass {missing}（rtgi.realtime=false？）")
    spatial = bool(params["rtgi.restir_spatial"])
    has_spatial = "restir_spatial" in pass_names
    if has_spatial != spatial:
        raise GtError(
            f"图里 restir_spatial={'在' if has_spatial else '不在'} 与 profile "
            f"rtgi.restir_spatial={lua_literal(spatial)} 不符（staging 覆写没生效？）")
    denoise_shape = bool(params["rtgi.denoise_shape"])
    split_tail = bool(params["rtgi.denoise_split_tail"])
    den_passes_present = sorted(pass_names & DENOISE_PASS_NAMES)
    if denoise_shape:
        must = {"rtgi_denoise_pack", "rtgi_denoise_temporal", "rtgi_denoise_unpack"}
        if not must <= pass_names:
            raise GtError(
                f"profile rtgi.denoise_shape=true 但图里缺去噪尾 pass "
                f"{sorted(must - pass_names)}")
    else:
        if den_passes_present:
            raise GtError(
                f"state-only/关尾 profile 要求图里没有去噪形状尾 pass（含时域），"
                f"但见 {den_passes_present}")
        den_atts = sorted(active & DENOISE_ATTACHMENT_NAMES)
        if den_atts:
            raise GtError(
                f"rtgi.denoise_shape=false 但图里申报了去噪尾附件 {den_atts}"
                "（去噪尾没关干净/旧 à-trous 尾不该申报这些）")
    split_atts = sorted(active & SPLIT_TAIL_ATTACHMENT_NAMES)
    if denoise_shape and split_tail and len(split_atts) != len(SPLIT_TAIL_ATTACHMENT_NAMES):
        raise GtError(
            f"profile denoise_shape=true + split_tail=true 但图里缺分通道附件"
            f"（有 {split_atts}，须 {sorted(SPLIT_TAIL_ATTACHMENT_NAMES)}）")
    if (not denoise_shape or not split_tail) and split_atts:
        raise GtError(
            f"profile split_tail 合取为 false（denoise_shape={lua_literal(denoise_shape)}, "
            f"denoise_split_tail={lua_literal(split_tail)}）但图里有分通道附件 {split_atts}")


def validate_log_profile(log: str, params: dict[str, object], log_path: Path) -> dict[str, object]:
    """引擎启动日志的回声值核对（请求值真的落到节点体/pass），返回实际生效字典。"""
    k_hits = re.findall(r"rtgi restir: init .*?余弦候选 K=(\d+)", log)
    if len(k_hits) != 1:
        raise GtError(f"{log_path}: 找不到唯一一条 `rtgi restir: init … 余弦候选 K=`（{len(k_hits)} 条）")
    actual_k = int(k_hits[0])
    if actual_k != int(params["rtgi.restir_candidates"]):
        raise GtError(
            f"ReSTIR 候选回声 K={actual_k} ≠ profile 请求 "
            f"{params['rtgi.restir_candidates']}（键没落到节点体？）")
    h_hits = re.findall(r"rtgi restir: temporal .*?静止档窗长 M 上限 = (\d+)", log)
    if len(h_hits) != 1:
        raise GtError(f"{log_path}: 找不到唯一一条 `rtgi restir: temporal … 静止档窗长 M 上限 = `"
                      f"（{len(h_hits)} 条）")
    actual_h = int(h_hits[0])
    if actual_h != int(params["rtgi.restir_history"]):
        raise GtError(
            f"ReSTIR 时域窗长回声 M={actual_h} ≠ profile 请求 "
            f"{params['rtgi.restir_history']}")
    spatial_hits = re.findall(
        r"rtgi restir: spatial .*?邻居 (\d+) 样本 / 半径 ([0-9.eE+-]+)", log)
    expected_spatial = bool(params["rtgi.restir_spatial"])
    if expected_spatial != (len(spatial_hits) == 1):
        raise GtError(
            f"rtgi restir: spatial 启动行条数 {len(spatial_hits)} 与 profile "
            f"rtgi.restir_spatial={lua_literal(expected_spatial)} 不符")
    actual = {
        "restir_candidates": actual_k,
        "restir_history": actual_h,
        "restir_spatial": expected_spatial,
        "restir_spatial_samples": None,
        "restir_spatial_radius": None,
        "denoise_shape": None,
        "denoise_split_tail": None,
    }
    if spatial_hits:
        actual["restir_spatial_samples"] = int(spatial_hits[0][0])
        actual["restir_spatial_radius"] = float(spatial_hits[0][1])
        if actual["restir_spatial_samples"] != int(params["rtgi.restir_spatial_samples"]):
            raise GtError(
                f"spatial 邻居数回声 {actual['restir_spatial_samples']} ≠ 请求 "
                f"{params['rtgi.restir_spatial_samples']}")
        if abs(actual["restir_spatial_radius"] - float(params["rtgi.restir_spatial_radius"])) > 1e-6:
            raise GtError(
                f"spatial 半径回声 {actual['restir_spatial_radius']} ≠ 请求 "
                f"{params['rtgi.restir_spatial_radius']}")
    den_pack = len(re.findall(r"rtgi: denoise_shape pack ", log))
    den_temp = len(re.findall(r"rtgi: denoise_shape temporal half-res", log))
    den_unpack = len(re.findall(r"rtgi: denoise_shape unpack ", log))
    expected_denoise = bool(params["rtgi.denoise_shape"])
    if expected_denoise:
        if (den_pack, den_temp, den_unpack) != (1, 1, 1):
            raise GtError(
                f"profile rtgi.denoise_shape=true 但日志回声条数 pack/temporal/unpack = "
                f"{(den_pack, den_temp, den_unpack)}（须 1/1/1）")
    elif den_pack or den_temp or den_unpack:
        raise GtError(
            f"profile rtgi.denoise_shape=false 但日志里仍出现去噪形状尾 pass（pack/temporal/"
            f"unpack = {(den_pack, den_temp, den_unpack)}）——关尾没生效")
    actual["denoise_shape"] = expected_denoise
    # split_tail 没有独立启动行：其合取后果由 /state 能力段附件核对（check_graph_rtgi_profile）
    actual["denoise_split_tail"] = bool(params["rtgi.denoise_split_tail"])
    return actual


# ── staging / RPC ──────────────────────────────────────────────────────────
def pick_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def set_jitter_only_period(scene_lua: Path, period: int) -> None:
    """把 taa.jitter_only_period 写进 staging scene.lua（无 taa 块则补块）。"""
    text = scene_lua.read_text(encoding="utf-8")
    if re.search(r"(?m)^[ \t]*jitter_only_period[ \t]*=", text):
        text = re.sub(r"(?m)^([ \t]*jitter_only_period[ \t]*=[ \t]*)[^,\n]+",
                      rf"\g<1>{period}", text, count=1)
    else:
        m = re.search(r"(?m)^([ \t]*)taa[ \t]*=[ \t]*\{", text)
        if m:
            insert_at = m.end()
            text = text[:insert_at] + f"\n        jitter_only_period = {period}," + text[insert_at:]
        else:
            close = text.rfind("}")
            if close < 0:
                raise GtError(f"{scene_lua}: 找不到 return 表结尾")
            text = text[:close] + f"    taa = {{ jitter_only_period = {period} }},\n" + text[close:]
    scene_lua.write_text(text, encoding="utf-8")


def stage_configs(base: Path, size: tuple[int, int], aa: str, period: int, port: int,
                  rtgi_params: dict[str, object]) -> None:
    if not base.is_dir():
        raise GtError(f"--config-base {base} 不是目录")
    if STAGING.exists():
        shutil.rmtree(STAGING)
    shutil.copytree(base, STAGING)
    runtime = STAGING / "runtime.lua"
    smoke.patch_lua(runtime, "headless", "true")
    smoke.patch_lua(runtime, "headless_size", f"{{ {size[0]}, {size[1]} }}")
    smoke.patch_lua(runtime, "render_scale", "1.0")
    smoke.patch_or_append_lua(runtime, "aa", f'"{aa}"')
    stage_rtgi_params(runtime, rtgi_params)
    diag = STAGING / "diagnostics.lua"
    smoke.patch_or_append_lua(diag, "rpc", "true")
    smoke.patch_or_append_lua(diag, "rpc_port", str(port))
    set_jitter_only_period(STAGING / "scene.lua", period)


def _dir_bytes(path: Path) -> int:
    return sum(p.stat().st_size for p in path.rglob("*") if p.is_file())


def wait_state(port: int, proc: subprocess.Popen, timeout: float) -> dict:
    """等引擎过完启动期（RPC 端口先于帧循环 bind，/state 在帧边界才兑现；启动期 504 是暂时）。"""
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise GtError(f"引擎在拿到 /state 之前退出（rc={proc.returncode}）")
        try:
            return regress._rpc(port, "/state", None, timeout=10)
        except Exception as exc:  # 504/连接重置 = 还没到帧边界
            last = str(exc)
            time.sleep(0.2)
    raise GtError(f"{timeout}s 内没拿到 /state（启动期卡住？最后错误：{last}）")


def wait_quit(proc: subprocess.Popen, port: int, rpc_alive: bool) -> str | None:
    if rpc_alive:
        try:
            regress._rpc(port, "/quit", {}, timeout=10)
        except Exception:
            pass
    try:
        proc.wait(timeout=30)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        return "POST /quit 后 30s 没退出（已 kill）"
    return None


def generate(args: argparse.Namespace) -> int:
    n = args.n
    period = args.jitter_period
    if period > 0 and period < n:
        raise GtError(f"--jitter-period {period} < --n {n}：前 {n} 帧会重复样本，不是 N 个独立采样")
    size = smoke.parse_size(args.size)
    if size is None:
        raise GtError("--size 需要 WxH")
    def _opt_bool(v: str | None) -> bool | None:
        if v is None:
            return None
        return v == "true"
    overrides = {
        "rtgi.restir_candidates": args.restir_candidates,
        "rtgi.restir_history": args.restir_history,
        "rtgi.restir_spatial": _opt_bool(args.restir_spatial),
        "rtgi.denoise_shape": _opt_bool(args.denoise_shape),
        "rtgi.denoise_split_tail": _opt_bool(args.denoise_split_tail),
    }
    rtgi_params = resolve_rtgi_params(args.rtgi_profile, overrides)
    start_frame = args.start_frame if args.start_frame is not None else (period or 64)
    if start_frame < 1:
        raise GtError("--start-frame 必须 ≥ 1")
    if period > 0 and start_frame % period != 0 and args.start_frame is None:
        start_frame = ((start_frame + period - 1) // period) * period
    out = Path(args.out).resolve()
    raw_dir = out / "raw"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    raw_dir.mkdir(parents=True)

    smoke.single_instance_or_die()
    port = pick_port()
    stage_configs(Path(args.config_base).resolve(), size, args.aa, period, port, rtgi_params)
    exe = BUILD_KDX / EXE_NAME
    if not exe.is_file():
        raise GtError(f"找不到 {exe}（先 just build）")
    env = dict(os.environ, KDX_CONFIG_DIR=str(STAGING))
    log_path = out / "engine.log"
    t_gen0 = time.monotonic()
    with log_path.open("w", encoding="utf-8") as logf:
        proc = subprocess.Popen([str(exe)], cwd=BUILD_KDX, env=env,
                                stdout=logf, stderr=subprocess.STDOUT)
        rpc_alive = False
        t_rpc = t_rb = 0.0
        try:
            regress._wait_rpc(port, proc, args.timeout, log_hint=str(log_path))
            rpc_alive = True
            # 等一帧，拿能力快照并核对图形态（aa=off / 无 TAA/FSR 附件 / rtgi profile 一致）
            state = wait_state(port, proc, args.timeout)
            t_rpc = time.monotonic()
            check_graph_not_temporal(state, rtgi_params)
            render = state.get("render", {})
            if abs(float(render.get("scale", -1)) - 1.0) > 1e-6:
                raise GtError(f"render_scale 生效值 {render.get('scale')} ≠ 1.0")
            if (int(render.get("windowWidth", 0)), int(render.get("windowHeight", 0))) != size:
                raise GtError(
                    f"后缓冲尺寸 {render.get('windowWidth')}x{render.get('windowHeight')} ≠ 请求 "
                    f"{size[0]}x{size[1]}")
            body = {
                "dir": str(raw_dir), "prefix": "raw_",
                "attachments": ["scene_hdr"], "frames": n,
                "start_frame": start_frame,
            }
            print(f"[gt] RPC 127.0.0.1:{port} ⟹ POST /readback frames={n} start_frame={start_frame} "
                  f"size={size[0]}x{size[1]} aa={args.aa} jitter_only_period={period} "
                  f"profile={args.rtgi_profile} rtgi={rtgi_params}")
            res = regress._rpc(port, "/readback", body, timeout=max(120, args.timeout))
            t_rb = time.monotonic()
        except Exception as exc:
            quit_err = wait_quit(proc, port, rpc_alive)
            log_tail = "\n".join(log_path.read_text(encoding="utf-8", errors="replace").splitlines()[-20:])
            raise GtError(f"采集失败：{exc}" + (f"（收尾：{quit_err}）" if quit_err else "")
                          + f"\n日志 {log_path}\n{log_tail}") from exc
        finally:
            if proc.poll() is None:
                wait_quit(proc, port, rpc_alive)
    t_gen1 = time.monotonic()
    log = log_path.read_text(encoding="utf-8", errors="replace")
    errors = [ln for ln in log.splitlines() if "[error]" in ln]
    if errors:
        raise GtError(f"引擎日志有 {len(errors)} 条 [error]（首条：{errors[0][:200]}）— {log_path}")
    log_actual = validate_log_profile(log, rtgi_params, log_path)

    frames_json = res.get("frames")
    if frames_json is None:
        raise GtError("多帧 /readback 回包缺 frames 数组（引擎侧 frames 循环没生效？）")
    if not isinstance(frames_json, list) or len(frames_json) != n:
        raise GtError(f"缺帧：回包 frames 条数 {len(frames_json) if isinstance(frames_json, list) else '?'} ≠ {n}")
    frame_nums = [int(f.get("frame", -1)) for f in frames_json]
    if frame_nums[0] != start_frame:
        raise GtError(f"首帧 {frame_nums[0]} ≠ start_frame {start_frame}（锚点没钉住）")
    manifests = []
    for i, entry in enumerate(frames_json):
        man_path = Path(entry["manifest"])
        if not man_path.is_file():
            raise GtError(f"缺帧 manifest：{man_path}")
        man = json.loads(man_path.read_text(encoding="utf-8"))
        validate_manifest_attachment(man_path.parent, man)
        manifests.append(man)
    validate_frozen_and_shape(manifests, frame_nums, size)

    vals_list = []
    got_size = None
    frame_dirs = [Path(e["manifest"]).parent for e in frames_json]
    for d, man in zip(frame_dirs, manifests):
        vals, w, h = read_scene_hdr_bin(d, man)
        if got_size is None:
            got_size = (w, h)
        elif got_size != (w, h):
            raise GtError(f"{d}: scene_hdr 尺寸 {w}x{h} 与首帧 {got_size} 不一致（错尺寸）")
        vals_list.append(vals)
    assert got_size is not None
    w, h = got_size
    if got_size != size:
        raise GtError(f"scene_hdr 尺寸 {w}x{h} ≠ 请求 {size[0]}x{size[1]}")
    prefixes = sorted({p for p in (4, 8, 16, 32, 64) if p <= n})
    mean_vals, readings, adjacent = mean_and_readings(vals_list, w, h, prefixes)
    validate_jitter_active(adjacent, args.min_adjacent_mae)
    readings["reference"] = {
        "aa": args.aa, "jitter_only_period": period, "start_frame": start_frame,
        "n": n, "size": [w, h], "render_scale": 1.0, "attachment": "scene_hdr",
        "domain": "linear HDR (pre-tonemap)", "config_base": str(Path(args.config_base).resolve()),
        "min_adjacent_mae": args.min_adjacent_mae,
        "rtgi_profile": {
            "name": args.rtgi_profile,
            "requested": {k: rtgi_params[k] for k in RTGI_PROFILE_KEYS},
            "actual_from_log": log_actual,
            "graph_checked": True,
        },
    }
    scene_hdr_bytes: list[int] = []
    for d, man in zip(frame_dirs, manifests):
        entry = next(a for a in man["attachments"] if a.get("name") == "scene_hdr")
        scene_hdr_bytes.append((d / entry["file"]).stat().st_size)
    readings["timing"] = {
        "engine_start_seconds": round(t_rpc - t_gen0, 3),
        "readback_seconds": round(t_rb - t_rpc, 3),
        "total_seconds": round(t_gen1 - t_gen0, 3),
        "readback_seconds_per_frame": round((t_rb - t_rpc) / n, 4) if n else None,
    }
    readings["raw"] = {
        "raw_dir": str(raw_dir),
        "total_bytes": _dir_bytes(raw_dir),
        "scene_hdr_bytes_per_frame": scene_hdr_bytes[0] if scene_hdr_bytes else None,
        "scene_hdr_bytes_total": sum(scene_hdr_bytes),
    }
    readings["frames_detail"] = [
        {"frame": m.get("frame"), "stepIndex": m.get("stepIndex"), "simHash": m.get("simHash"),
         "manifest": str(p)} for m, p in zip(manifests, [Path(e["manifest"]) for e in frames_json])
    ]
    payload = mean_vals.tobytes()
    if sys.byteorder != "little":
        tmp = array.array("f", mean_vals)
        tmp.byteswap()
        payload = tmp.tobytes()
    gt_bytes = encode_raw(w, h, "rgba32_sfloat", payload)
    gt_path = out / "gt_scene_hdr.bin"
    gt_path.write_bytes(gt_bytes)
    readings["gt_sha256"] = hashlib.sha256(gt_bytes).hexdigest()
    (out / "readings.json").write_text(json.dumps(readings, ensure_ascii=False, indent=2) + "\n",
                                       encoding="utf-8")
    manifest = {
        "schema": "gt-static-ref-v1",
        "reference": readings["reference"],
        "rtgi_profile_requested": {k: rtgi_params[k] for k in RTGI_PROFILE_KEYS},
        "rtgi_profile_effective": log_actual,
        "timing": readings["timing"],
        "raw": readings["raw"],
        "frame_numbers": frame_nums,
        "gt": {"file": "gt_scene_hdr.bin", "format": "rgba32_sfloat",
               "width": w, "height": h, "sha256": readings["gt_sha256"]},
        "frames": frames_json,
        "engine_log": str(log_path),
        "engine_errors": 0,
        "git_commit": subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
                                     capture_output=True, text=True).stdout.strip(),
        "hostname": socket.gethostname(),
    }
    (out / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                                       encoding="utf-8")
    print(f"[gt] GT {gt_path} sha256={readings['gt_sha256'][:16]}… "
          f"mean_abs_adjacent={readings['mean_abs_adjacent']:.6g} "
          f"single_frame_vs_mean_mae={readings['single_frame_vs_mean_mae']:.6g} "
          f"readback={readings['timing']['readback_seconds']}s "
          f"raw={readings['raw']['total_bytes']}B")
    for pair in readings["pairs"]:
        print(f"[gt] N={pair['n']:>3} vs {pair['n2']:>3}: mae={pair['mae']:.6g} "
              f"rms={pair['rms']:.6g} max_abs={pair['max_abs']:.6g}")
    return 0


# ── selftest（离线正反锚）──────────────────────────────────────────────────
def _synth_frames(n: int, w: int, h: int) -> list[list[float]]:
    """Halton(2) 亚像素 x + 一条硬边：值 = clamp(0.5 + x*2, 0, 1)（真值均值 0.5）。
    边使前缀样本均值误差随 N 单调下降（正锚：N 增大残差下降）。"""
    def halton(i: int, b: int) -> float:
        r, f = 0.0, 1.0 / b
        while i > 0:
            r += f * (i % b)
            i //= b
            f /= b
        return r
    out = []
    for i in range(1, n + 1):
        x = halton(i, 2) - 0.5
        v = max(0.0, min(1.0, 0.5 + 2.0 * x))
        vals = []
        for p in range(w * h):
            base = 0.2 + 0.6 * ((p % w) / max(1, w - 1))
            vals += [base * v, base * v * 0.5, base * v * 0.25, 1.0]
        out.append(vals)
    return out


def _run_stats(frames: list[list[float]], w: int, h: int) -> tuple[array.array, dict]:
    vals = []
    for f in frames:
        bits = array.array("H")
        for v in f:
            bits.append(struct.unpack("<H", struct.pack("<e", v))[0])
        vals.append(array.array("f", (HALF_LUT[b] for b in bits)))
    mean, readings, _ = mean_and_readings(vals, w, h, [4, 8, 16, 32, 64])
    return mean, readings


def selftest() -> int:
    w, h = 8, 4
    frames = _synth_frames(64, w, h)
    # ① identity 复制 = 0 误差（同一帧复制 N 份，均值逐位等于该帧）
    one = frames[0]
    mean, _ = _run_stats([one] * 8, w, h)
    err = max(abs(mean[i] - struct.unpack("<e", struct.pack("<e", one[i]))[0])
              for i in range(len(one)))
    if err != 0.0:
        raise GtError(f"selftest identity: 复制均值误差 {err} ≠ 0")
    # ② 正锚：N 增大残差下降 + 少样本残差更大（反锚）
    _, r = _run_stats(frames, w, h)
    pairs = {(p["n"], p["n2"]): p["mae"] for p in r["pairs"]}
    if not (pairs[(4, 8)] > pairs[(8, 16)] > pairs[(16, 32)] > pairs[(32, 64)]):
        raise GtError(f"selftest 收敛正锚不成立：{pairs}")
    # ③ 反锚：jitter 关（全同帧）必须被 validate_jitter_active 检出
    for low in ([0.0] * 7, [0.0002] * 7):
        try:
            validate_jitter_active(low, 1e-3)
            raise GtError("selftest 反锚: jitter 关（低于地板）没被检出")
        except GtError as e:
            if "jitter_inactive" not in str(e):
                raise
    validate_jitter_active([0.03] * 7, 1e-3)  # 正向对照：高于地板必过
    # ④ 反锚：混 TAA/FSR 输出（taa_out）被 manifest 校验拒
    with tempfile.TemporaryDirectory(prefix="gt_selftest_") as td:
        d = Path(td)
        man = {"attachments": [{"name": "taa_out", "file": "x.bin"}]}
        try:
            validate_manifest_attachment(d, man)
            raise GtError("selftest 反锚: taa_out 附件没被拒")
        except GtError as e:
            if "scene_hdr" not in str(e) and "taa_out" not in str(e):
                raise
        # ⑤ 反锚：缺帧 / 不连续（validate_frozen_and_shape）
        base = {"camera": {"position": [1, 2, 3]}, "renderOrigin": [0, 0, 0],
                "frame": 10, "attachments": [{"name": "scene_hdr", "width": w, "height": h}]}
        man2 = dict(base, frame=12)
        try:
            validate_frozen_and_shape([base, man2], [10, 12], (w, h))
            raise GtError("selftest 反锚: 缺帧/不连续没被拒")
        except GtError:
            pass
        # ⑥ 反锚：错尺寸
        bad_size = dict(base, frame=10, attachments=[{"name": "scene_hdr", "width": w + 1, "height": h}])
        try:
            validate_frozen_and_shape([bad_size], [10], (w, h))
            raise GtError("selftest 反锚: 错尺寸没被拒")
        except GtError:
            pass
        # ⑦ 反锚：非有限值（NaN）在 decode 层当场拒
        nan_payload = struct.pack("<4e", 1.0, math.nan, 0.0, 1.0)
        try:
            decode_rgba16f(nan_payload, d / "nan.bin")
            raise GtError("selftest 反锚: NaN 没被拒")
        except GtError as e:
            if "非有限" not in str(e):
                raise
        # ⑧ 反锚：相机变化（状态不冻结）被拒
        moved = dict(base, frame=11, camera={"position": [1, 2, 4]})
        try:
            validate_frozen_and_shape([base, moved], [10, 11], (w, h))
            raise GtError("selftest 反锚: 相机变化没被拒")
        except GtError:
            pass
        # ⑨ profile 正反锚：合法基线可解析；非法域 / 蕴含冲突 / 缺键被拒
        p_ok = resolve_rtgi_params("state_only_k8")
        if p_ok["rtgi.restir_candidates"] != 8 or p_ok["rtgi.restir_history"] != 0 \
                or p_ok["rtgi.denoise_shape"] is not False:
            raise GtError(f"selftest profile 正锚: state_only_k8 解析出 {p_ok}")
        if DEFAULT_RTGI_PROFILE not in RTGI_PROFILES:
            raise GtError(f"selftest profile 正锚: 默认 profile {DEFAULT_RTGI_PROFILE} 未登记")
        for bad in (
            lambda: resolve_rtgi_params("state_only_k1", {"rtgi.restir_candidates": 0}),
            lambda: resolve_rtgi_params("state_only_k1", {"rtgi.restir_candidates": 9}),
            lambda: resolve_rtgi_params("state_only_k1", {"rtgi.restir_history": 21}),
            lambda: resolve_rtgi_params("state_only_k1", {"rtgi.restir_spatial_samples": 9}),
            lambda: resolve_rtgi_params("state_only_k1", {"rtgi.restir_spatial_radius": 0.0}),
            lambda: resolve_rtgi_params("state_only_k1", {"rtgi.denoise_shape": False,
                                                          "rtgi.denoise_split_tail": True}),
            lambda: resolve_rtgi_params("no_such_profile"),
        ):
            try:
                bad()
                raise GtError("selftest profile 反锚: 非法档/非法蕴含没被拒")
            except GtError:
                pass
        # ⑩ staging 缺键反锚：缺 rtgi.denoise_split_tail 必须点名而不是静默回落
        partial = d / "runtime_missing_key.lua"
        partial.write_text(
            "return {\n    rtgi = {\n        restir_candidates = 1,\n"
            "        restir_history = 8,\n        restir_spatial = false,\n"
            "        restir_spatial_samples = 2,\n        restir_spatial_radius = 32.0,\n"
            "        denoise_shape = true,\n    },\n}\n", encoding="utf-8")
        try:
            stage_rtgi_params(partial, resolve_rtgi_params("delivery_1a"))
            raise GtError("selftest 缺键反锚: staging 缺键没被拒")
        except GtError as e:
            if "denoise_split_tail" not in str(e):
                raise
        # ⑪ 图形态正反锚：state_only 图过；混入 denoise_temporal / spatial 不符 / split 附件不符被拒
        def fake_state(passes, atts):
            return {"capabilities": {"passes": [{"name": n} for n in passes],
                                     "attachments": [{"name": n, "reserved": False} for n in atts]},
                    "fsr": {"gateOpen": False}}
        core = ["restir_init", "restir_temporal", "restir_resolve"]
        check_graph_not_temporal(fake_state(core, ["scene_hdr"]),
                                 resolve_rtgi_params("state_only_k1"))
        for passes, atts, prof in (
            (core + ["rtgi_denoise_temporal"], ["scene_hdr"], "state_only_k1"),
            (core + ["restir_spatial"], ["scene_hdr"], "state_only_k1"),
            (core, ["scene_hdr", "rtgi_denoise_accum"], "state_only_k1"),
            (core + ["rtgi_denoise_pack"], ["scene_hdr"], "delivery_1a"),
            (core + ["rtgi_denoise_pack", "rtgi_denoise_temporal", "rtgi_denoise_unpack"],
             ["scene_hdr"], "delivery_1a"),
        ):
            try:
                check_graph_not_temporal(fake_state(passes, atts), resolve_rtgi_params(prof))
                raise GtError(f"selftest 图形态反锚没被拒: {prof} passes={passes} atts={atts}")
            except GtError:
                pass
        check_graph_not_temporal(
            fake_state(core + ["restir_spatial"], ["scene_hdr"]),
            resolve_rtgi_params("state_only_k8_spatial"))
        check_graph_not_temporal(
            fake_state(core + ["rtgi_denoise_pack", "rtgi_denoise_temporal",
                               "rtgi_denoise_unpack"],
                       ["scene_hdr", "rtgi_fixed_variance", "rtgi_denoise_viewz"]),
            resolve_rtgi_params("delivery_1a"))
        # ⑫ 引擎日志回声正反锚
        log_ok = "\n".join([
            "rtgi restir: init half-res 320x180 / workgroup 8x8 / 余弦候选 K=8（...）",
            "rtgi restir: temporal half-res 320x180 / workgroup 8x8 / 静止档窗长 M 上限 = 0（...）",
        ])
        act = validate_log_profile(log_ok, resolve_rtgi_params("state_only_k8"), d / "log_ok")
        if act["restir_candidates"] != 8 or act["restir_history"] != 0 \
                or act["restir_spatial"] is not False or act["denoise_shape"] is not False:
            raise GtError(f"selftest 日志回声正锚不符：{act}")
        for bad_log in (
            log_ok.replace("K=8", "K=1"),
            log_ok.replace("M 上限 = 0", "M 上限 = 8"),
            log_ok + "\nrtgi: denoise_shape pack half-res 320x180 / workgroup 8x8",
            log_ok + "\nrtgi restir: spatial half-res 320x180 / workgroup 8x8 / 邻居 2 样本 / 半径 32",
        ):
            try:
                validate_log_profile(bad_log, resolve_rtgi_params("state_only_k8"), d / "log_bad")
                raise GtError("selftest 日志回声反锚没被拒")
            except GtError:
                pass
    print("[gt] selftest PASS（identity/收敛/少样本/关抖动/混TAA/缺帧/错尺寸/非有限/相机变化/"
          "profile域/蕴含/缺键/图形态/日志回声）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="静态参考 GT 生成（dev-only）")
    sub = ap.add_subparsers(dest="cmd")
    g = sub.add_parser("generate", help="起引擎连拍 N 帧并生成静态参考 GT")
    g.add_argument("--out", default=str(ROOT / "build" / "gt_dataset" / "static_ref" / "bistro"))
    g.add_argument("--n", type=int, default=16)
    g.add_argument("--jitter-period", type=int, default=64,
                   help="taa.jitter_only_period（0 = 关，用于反锚；默认 64）")
    g.add_argument("--start-frame", type=int, default=None)
    g.add_argument("--size", default="640x360")
    g.add_argument("--aa", default="off", choices=["off", "taa", "fsr"])
    g.add_argument("--config-base", default=str(ROOT / "configs"))
    g.add_argument("--rtgi-profile", default=DEFAULT_RTGI_PROFILE,
                   choices=sorted(RTGI_PROFILES),
                   help="RTGI 参考 profile（staging 覆写；默认 delivery_1a = 现 1A 行为）")
    g.add_argument("--restir-candidates", type=int, default=None,
                   help="覆写 rtgi.restir_candidates（合法域 1..8）")
    g.add_argument("--restir-history", type=int, default=None,
                   help="覆写 rtgi.restir_history（合法域 0..20；0 = 每帧 state-only）")
    g.add_argument("--restir-spatial", type=str, choices=["true", "false"], default=None,
                   help="覆写 rtgi.restir_spatial")
    g.add_argument("--denoise-shape", type=str, choices=["true", "false"], default=None,
                   help="覆写 rtgi.denoise_shape")
    g.add_argument("--denoise-split-tail", type=str, choices=["true", "false"], default=None,
                   help="覆写 rtgi.denoise_split_tail（须配 denoise_shape=true）")
    g.add_argument("--timeout", type=int, default=120)
    g.add_argument("--min-adjacent-mae", type=float, default=1e-3,
                   help="抖动存在性地板（相邻帧 mean|Δ| 低于它 = jitter_inactive；0 = 只查全同）")
    sub.add_parser("selftest", help="离线正反锚")
    args = ap.parse_args()
    try:
        if args.cmd == "selftest":
            return selftest()
        if args.cmd in (None, "generate"):
            if args.cmd is None:
                # 默认 generate（缺省值需要补到 args）
                args = ap.parse_args(["generate"] + sys.argv[1:])
            return generate(args)
        raise GtError(f"未知子命令 {args.cmd}")
    except GtError as exc:
        print(f"[gt] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
