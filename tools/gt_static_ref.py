#!/usr/bin/env python3
"""静态参考 GT 生成（dev-only，阶段 1A）。

参考口径（docs/上采样可微训练_plan.md §3.1 / 阶段 1A）：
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

子命令：
  generate  起引擎、连拍 N 帧、算均值与收敛读数、写产物（默认）
  selftest  纯离线正反锚（identity=0、收敛下降、少样本变差、jitter 关被检出、
            TAA/错附件被检出、缺帧/错尺寸/非有限 fail-fast）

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


# ── KDXRAW01 容器（kdx/base/raw_image.cppm 的同一份头布局）──────────────────
RAW_HEADER_BYTES = 64
RAW_MAGIC = b"KDXRAW01"
RAW_FORMAT_BPP = {
    "r8_unorm": 1, "rg16_snorm": 4, "rg16_sfloat": 4, "r16_sfloat": 2,
    "r16_snorm": 2, "rgba32_sfloat": 16, "rgba16_sfloat": 8,
    "rgba8_srgb": 4, "rgba8_unorm": 4,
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


def check_graph_not_temporal(state: dict) -> None:
    """结构闸：aa 档必须是 off（图里不得有活跃的 TAA/FSR 时域 pass 或非 reserved 附件）。

    注意：`taa_out`/`taa_hist` 在 base 图里是 **reserved 占位**（S4.5，常驻但无 pass 引用），
    所以只认「非 reserved」的附件与 pass 名单，不能拿附件名存在与否当门（会误杀出厂档）。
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


def stage_configs(base: Path, size: tuple[int, int], aa: str, period: int, port: int) -> None:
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
    diag = STAGING / "diagnostics.lua"
    smoke.patch_or_append_lua(diag, "rpc", "true")
    smoke.patch_or_append_lua(diag, "rpc_port", str(port))
    set_jitter_only_period(STAGING / "scene.lua", period)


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
    stage_configs(Path(args.config_base).resolve(), size, args.aa, period, port)
    exe = BUILD_KDX / EXE_NAME
    if not exe.is_file():
        raise GtError(f"找不到 {exe}（先 just build）")
    env = dict(os.environ, KDX_CONFIG_DIR=str(STAGING))
    log_path = out / "engine.log"
    with log_path.open("w", encoding="utf-8") as logf:
        proc = subprocess.Popen([str(exe)], cwd=BUILD_KDX, env=env,
                                stdout=logf, stderr=subprocess.STDOUT)
        rpc_alive = False
        try:
            regress._wait_rpc(port, proc, args.timeout, log_hint=str(log_path))
            rpc_alive = True
            # 等一帧，拿能力快照并核对图形态（aa=off / 无 TAA/FSR 附件）
            state = wait_state(port, proc, args.timeout)
            check_graph_not_temporal(state)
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
                  f"size={size[0]}x{size[1]} aa={args.aa} jitter_only_period={period}")
            res = regress._rpc(port, "/readback", body, timeout=max(120, args.timeout))
        except Exception as exc:
            quit_err = wait_quit(proc, port, rpc_alive)
            log_tail = "\n".join(log_path.read_text(encoding="utf-8", errors="replace").splitlines()[-20:])
            raise GtError(f"采集失败：{exc}" + (f"（收尾：{quit_err}）" if quit_err else "")
                          + f"\n日志 {log_path}\n{log_tail}") from exc
        finally:
            if proc.poll() is None:
                wait_quit(proc, port, rpc_alive)
    log = log_path.read_text(encoding="utf-8", errors="replace")
    errors = [ln for ln in log.splitlines() if "[error]" in ln]
    if errors:
        raise GtError(f"引擎日志有 {len(errors)} 条 [error]（首条：{errors[0][:200]}）— {log_path}")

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
          f"mean_abs_adjacent={readings['mean_abs_adjacent']:.6g}")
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
    print("[gt] selftest PASS（identity/收敛/少样本/关抖动/混TAA/缺帧/错尺寸/非有限/相机变化）")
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
