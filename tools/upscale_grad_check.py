#!/usr/bin/env python3
"""upscale_grad_check —— 阶段 3 小步 I（可微层）的 dev-only 验收编排（stdlib-only）。

四件事（全部离线可跑；不进 `just gates`）：
  1. **反向入口编译门**：用本仓 SLANG_FLAGS（从 `build/kdx/generated_shaders/shader_recipes.tsv`
     的 `#COMMON` 行读取 —— 与 `cmake/KdxSlang.cmake` 的 SLANG_FLAGS 同源，不在此抄第二份）编译
     `tools/fsr_own_grad/upscale_grad_entry.comp.slang`（8 pass 连续数学 `bwd_diff` 链）到
     SPIR-V；rc != 0 即失败；产物落盘 `build/fsr_own_grad/upscale_grad_entry.comp.spv`。
  2. **有限差分 / 解析梯度对拍**：用 `slangc -target cpp` 把 `tools/fsr_own_grad/
     upscale_grad_probe.slang` 生成 C++，g++ 编成共享库，ctypes 调每个 case 的
     `bwd_diff` 解析梯度；Python 侧用独立 **f64** 参考函数 + 中心差分（h = max(1e-7, |x|·1e-5)）
     对拍。RCAS 的近似倒数按固定梯度表 grad_52/grad_54 口径：前向值逐位等于实际
     `upscaleApproximateReciprocalMedium`，反向导数是**对实际前向近似倒数函数取确定性中心
     差分导数**（`h=|v|*1e-4`，v=0→1e-6；不是整函数 stop-grad，也不是光滑 proxy），参考侧
     `recip_lin_base` 与 Slang 的 `upscaleApproxReciprocalDeriv` 同式。逐 case 给
     primal/梯度误差读数与容差。
  3. **正反锚**：
     · 正锚 = 全部 case 在容差内 PASS（且 f32 primal 与 f64 参考一致）；
     · 反锚① = 故意放大 seed 1.5× 的 `upscale_probe_bad_grad` 必须被同一检具判 FAIL；
     · 反锚② = 临时副本篡改 `upscale_common.slang` 的 `upscaleRgbToLuma` 前向式后重编探针，
       case 0 必须 FAIL（证明检具抓得住函数/梯度破坏）。
  4. **cross-module bwd_diff bug 探针**（`tools/slang_bwd_diff_probe.py`，stdlib-only）：
     按当前 slangc 版本断言 2026.16 BUG_PRESENT / 2026.22.1+ FIXED（不把修复当失败），
     薄包装 control_wrapper 恒 FIXED，2026.16 裸 repro 不报 bug 即红（反锚）。

退出码 = 0 仅当编译门 rc=0、全部正锚 PASS、两个反锚按预期 FAIL、bug 探针通过。报告落盘 JSON。
"""
from __future__ import annotations

import ctypes
import hashlib
import json
import math
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import slang_locator  # noqa: E402

GRAD_DIR = ROOT / "tools" / "fsr_own_grad"
OUT_DIR = ROOT / "build" / "fsr_own_grad"
RECIPES = ROOT / "build" / "kdx" / "generated_shaders" / "shader_recipes.tsv"
KDX_SHADERS = ROOT / "kdx" / "shaders"
PROBE_SRC = GRAD_DIR / "upscale_grad_probe.slang"
ENTRY_SRC = GRAD_DIR / "upscale_grad_entry.comp.slang"
SPV_OUT = OUT_DIR / "upscale_grad_entry.comp.spv"
PROBE_CPP = OUT_DIR / "upscale_grad_probe.cpp"
PROBE_SO = OUT_DIR / "libupscale_grad_probe.so"
REPORT = OUT_DIR / "gradient_report.json"
COMPILE_LOG = OUT_DIR / "compile.log"

SEED2 = (0.37, -0.61)
SEED3 = (0.37, -0.61, 0.83)
SEED4 = (0.37, -0.61, 0.83, -0.29)
EPS = 6.10e-05
FP16_MAX = 65504.0
FP32_MIN = 1.175494351e-38
TONEMAP_EPS = 6.10e-05
K_RCAS_LIMIT = 0.25 - 1.0 / 16.0


def fail(msg: str) -> None:
    print(f"\033[1;31m[upscale-grad-ERROR]\033[0m {msg}", file=sys.stderr)
    raise SystemExit(1)


def run(cmd: list[str], log: list[str]) -> subprocess.CompletedProcess:
    log.append("$ " + " ".join(str(c) for c in cmd))
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    if p.stdout:
        log.append(p.stdout.rstrip())
    if p.stderr:
        log.append(p.stderr.rstrip())
    log.append(f"rc={p.returncode}")
    return p


def find_slangc() -> Path:
    """与 cmake/SlangFetch.cmake 同优先级：SLANGC_DIR → build info → 系统 PATH → 预构建。"""
    try:
        return slang_locator.find_slangc(ROOT)
    except FileNotFoundError as exc:
        raise SystemExit(str(exc)) from exc


PRELUDE_MARKER = (
    "#ifdef SLANG_PRELUDE_NAMESPACE\n"
    "using namespace SLANG_PRELUDE_NAMESPACE;\n"
    "#endif"
)


def normalize_prelude(generated: str, slangc: Path) -> tuple[str, Path]:
    """系统 slang `-target cpp` 会内嵌 prelude（SLANG_PRELUDE_STD 为空，g++16 下编不过）；
    归一成 `#include <slang-cpp-prelude.h>`（仅 dev 探针工具兼容，不进生产构建）。
    若生成物已自带可用的 prelude include 则原样返回。"""
    m = re.search(r'#include\s+"([^"]*slang-cpp-prelude\.h)"', generated)
    if m:
        p = Path(m.group(1))
        if p.is_file():
            return generated, p.parent
    header = slang_locator.find_prelude_header(slangc, ROOT)
    if header is None:
        candidates = [
            Path("/usr/include/shader-slang/slang-cpp-prelude.h"),
            Path("/usr/local/include/shader-slang/slang-cpp-prelude.h"),
            ROOT / "build" / "_deps" / "slang-prebuilt-src" / "include" / "slang-cpp-prelude.h",
        ]
        raise RuntimeError(f"找不到 slang-cpp-prelude.h（候选：{candidates}）")
    idx = generated.find(PRELUDE_MARKER)
    if idx < 0:
        raise RuntimeError("生成 C++ 里找不到 prelude 边界（既无 include 也无 SLANG_PRELUDE_NAMESPACE 标记）")
    body = generated[idx + len(PRELUDE_MARKER):]
    return f'#include "{header}"\n{body}', header.parent


def read_slang_flags() -> list[str]:
    if not RECIPES.exists():
        fail(f"缺 {RECIPES}（先 just config / just build 生成 shader_recipes.tsv）")
    for line in RECIPES.read_text().splitlines():
        if line.startswith("#COMMON\t"):
            flags = line.split("\t", 1)[1].strip().split()
            if not flags:
                fail("#COMMON 行 flags 为空")
            return flags
    fail("shader_recipes.tsv 缺 #COMMON 行")


def f32(x: float) -> float:
    return struct.unpack("<f", struct.pack("<f", float(x)))[0]


def approx_recip_medium_b_f32(value: float) -> float:
    """位技巧初值 b = asfloat(0x7ef19fff - asuint(value))。"""
    bits = struct.unpack("<I", struct.pack("<f", f32(value)))[0]
    b_bits = (0x7EF19FFF - bits) & 0xFFFFFFFF
    return struct.unpack("<f", struct.pack("<I", b_bits))[0]


def approx_recip_medium_f32(value: float) -> float:
    """vendor ffxApproximateReciprocalMedium 的 fp32 位技巧（按 f32 逐步舍入）。"""
    b = approx_recip_medium_b_f32(value)
    t = f32(f32(-f32(b) * f32(value)) + 2.0)
    return f32(f32(b) * t)


def approx_recip_deriv_f32(value: float) -> float:
    """与实际前向近似倒数函数同式的确定性中心差分导数（f32，h = |v|*1e-4 或 v=0→1e-6）。"""
    v = f32(value)
    av = f32(abs(v))
    h = f32(f32(av * f32(1e-4)) if av > 0.0 else f32(1e-6))
    ap = approx_recip_medium_f32(f32(v + h))
    am = approx_recip_medium_f32(f32(v - h))
    return f32(f32(f32(ap - am)) / f32(f32(2.0) * h))


def recip_lin_base(value: float):
    """中心点线性化 (v0, approx(v0), deriv(v0))：恒值匹配+导数匹配 Slang 导数载体。"""
    v0 = f32(value)
    return (v0, approx_recip_medium_f32(v0), approx_recip_deriv_f32(v0))


def recip_lin_eval(lin, value: float) -> float:
    v0, a0, d0 = lin
    return a0 + d0 * (value - v0)


def sat(x: float) -> float:
    return min(1.0, max(0.0, x))


def sign(x: float) -> float:
    return 0.0 if x == 0.0 else (1.0 if x > 0.0 else -1.0)


def lerp(a: float, b: float, t: float) -> float:
    return a + (b - a) * t


def rgb_to_luma(rgb):
    return rgb[0] * 0.2126 + rgb[1] * 0.7152 + rgb[2] * 0.0722


def perceived_luma(rgb):
    lum = rgb_to_luma(rgb)
    if lum <= 216.0 / 24389.0:
        p = lum * (24389.0 / 27.0)
    else:
        p = lum ** (1.0 / 3.0) * 116.0 - 16.0
    return p * 0.01


def view_depth_meters(dev_depth, dvx, dvy, factor):
    return (dvy / (dev_depth - dvx)) * factor


def depth_threshold(ndm):
    return lerp(0.25, 0.75, sat(ndm / 100.0))


def get4k_velocity(mvx, mvy):
    return math.hypot(mvx * 3840.0, mvy * 2160.0)


def min_div_max(v0, v1, on_zero):
    m = max(v0, v1)
    if m != 0.0:
        return min(v0, v1) / m
    return on_zero


def auto_exposure_from_lavg(lavg):
    avg = math.exp(lavg)
    expo_iso100 = math.log2((avg * 100.0) / 12.5)
    max_lum = (78.0 / (0.65 * 100.0)) * (2.0 ** expo_iso100)
    return 1.0 / max_lum


def log_luma_clamped(luma):
    return max(EPS, math.log(luma))


def smooth_log_luma(cur, prev, dt):
    v = cur
    if prev < 1e4:
        v = prev + (v - prev) * (1.0 - math.exp(-dt))
        v = max(0.0, v)
    return v


def rgb_to_ycocg(rgb):
    r, g, b = rgb
    return (0.25 * r + 0.5 * g + 0.25 * b,
            0.5 * r - 0.5 * b,
            -0.25 * r + 0.5 * g - 0.25 * b)


def ycocg_to_rgb(yc):
    y, co, cg = yc
    return (y + co - cg, y + cg, y - co - cg)


def tonemap(rgb):
    d = max(max(0.0, rgb[0]), max(rgb[1], rgb[2])) + 1.0
    return (rgb[0] / d, rgb[1] / d, rgb[2] / d)


def inverse_tonemap(rgb):
    d = max(TONEMAP_EPS, 1.0 - max(rgb[0], max(rgb[1], rgb[2])))
    return (rgb[0] / d, rgb[1] / d, rgb[2] / d)


def dot3(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def lanczos2_noclamp(x):
    if abs(x) < EPS:
        return 1.0
    return (math.sin(math.pi * x) / (math.pi * x)) * (
        math.sin(0.5 * math.pi * x) / (0.5 * math.pi * x))


def lanczos2(x):
    return lanczos2_noclamp(min(abs(x), 2.0))


def lanczos2_approx_sq_noclamp(x2):
    a = (2.0 / 5.0) * x2 - 1.0
    b = (1.0 / 4.0) * x2 - 1.0
    return ((25.0 / 16.0) * a * a - (25.0 / 16.0 - 1.0)) * (b * b)


def lanczos2_approx_sq(x2):
    return lanczos2_approx_sq_noclamp(min(x2, 4.0))


def upsample_lanczos_weight(ox, oy, kw):
    bx, by = ox * kw, oy * kw
    return lanczos2_approx_sq(bx * bx + by * by)


def clamp_uv(uv):
    tx, ty = 1920.0, 1080.0
    sx, sy = uv[0] * tx, uv[1] * ty
    cx = max(0.5, min(sx, tx - 0.5))
    cy = max(0.5, min(sy, ty - 0.5))
    return (cx / 3840.0, cy / 2160.0)


def bilinear_weights(uv):
    sx = uv[0] * 1920.0 - 0.5
    sy = uv[1] * 1080.0 - 0.5
    fx = sx - math.floor(sx)
    fy = sy - math.floor(sy)
    return ((1.0 - fx) * (1.0 - fy), fx * (1.0 - fy),
            (1.0 - fx) * fy, fx * fy)


def rect_box_value(c0, c1, w0, w1):
    # AddInitialSample -> AddSample(false) -> ComputeVarianceBoxData，返回 dot(SEED3, boxVec)
    box_c = tuple(c0[i] * w0 for i in range(3))
    box_v = tuple(c0[i] * (c0[i] * w0) for i in range(3))
    weight = w0
    box_c = tuple(box_c[i] + c1[i] * w1 for i in range(3))
    box_v = tuple(box_v[i] + c1[i] * (c1[i] * w1) for i in range(3))
    weight += w1
    weight = weight if abs(weight) > FP32_MIN else 1.0
    box_c = tuple(box_c[i] / weight for i in range(3))
    box_v = tuple(box_v[i] / weight for i in range(3))
    std = tuple(math.sqrt(abs(box_v[i] - box_c[i] * box_c[i])) for i in range(3))
    return dot3(SEED3, std)


def base_acc_weight(accumulation, velocity, vf):
    base = accumulation
    t = sat(max(0.0, (velocity * vf) / 0.5))
    base = min(base, lerp(base, 0.15, t))
    return base


def accumulate_color_value(up, up_w, hist, hist_w):
    hist_w = hist_w * (1.0 if hist_w > EPS else 0.0)
    hist_w = max(EPS, hist_w + up_w)
    up = rgb_to_ycocg(tonemap(ycocg_to_rgb(up)))
    hist = rgb_to_ycocg(tonemap(ycocg_to_rgb(hist)))
    alpha = sat(up_w / hist_w)
    hist = tuple(lerp(hist[i], up[i], alpha) for i in range(3))
    hist = ycocg_to_rgb(hist)
    hist = inverse_tonemap(hist)
    return dot3(SEED3, hist)


def lanczos2_resample_x(c0, c1, c2, c3, t):
    w0 = lanczos2(-1.0 - t)
    w1 = lanczos2(-0.0 - t)
    w2 = lanczos2(1.0 - t)
    w3 = lanczos2(2.0 - t)
    return (w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3) / (w0 + w1 + w2 + w3)


def update_accumulation_pure(acc, sc, disocc, added, min_disocc):
    acc = lerp(acc, 0.0, sc)
    acc = lerp(acc, min(min_disocc, acc), disocc)
    r = math.floor(acc * 100.0 + 0.5)  # Slang round for positive values
    acc *= 1.0 if r > 1.0 else 0.0
    frames = sat(acc + added)
    return acc, frames


def shading_change_value(s0, s1, s2, scale):
    vals = [s0, s1, s2]
    sc = 0.0
    for v in vals:
        if v > 0.0:
            sc = max(sc, v) * scale
    return sc


def compute_min_difference(s0, s1):
    a = sorted(s0)
    b = sorted(s1)
    min_diff = FP16_MAX - 1.0
    ia = 0
    ib = 0
    max_sample = min(a[4], b[4])
    if max_sample > FP32_MIN:
        for _ in range(5):
            if not (min_diff < FP16_MAX):
                break
            diff = a[ia] - b[ib]
            if abs(diff) > EPS:
                diff = sign(diff) * (1.0 - min_div_max(a[ia], b[ib], 0.0))
                min_diff = diff if abs(diff) < abs(min_diff) else min_diff
                # 逐句顺序同 vendor/Slang：`a` 更新后，下一句的 `b` 判据用新 `a`
                ia += 1 if a[ia] < b[ib] else 0
                ib += 1 if a[ia] >= b[ib] else 0
            else:
                min_diff = FP16_MAX
    return min_diff * (1.0 if min_diff < (FP16_MAX - 1.0) else 0.0)


def luma_instability_factor(hist, cur, exp):
    luma_instability = 0.0
    diffs0 = cur - hist[0]
    sim0 = min_div_max(cur, hist[0], 1.0)
    max_sim = sim0
    if sim0 < 1.0:
        for i in range(1, 4):
            h = hist[i]
            diffs1 = cur - h
            sim1 = min_div_max(cur, h, 0.0)
            if sign(diffs0) == sign(diffs1):
                max_sim = max(max_sim, sim1)
        luma_instability = 1.0 if max_sim > sim0 else 0.0
    new_w = hist[2]
    new_w /= exp
    factor = luma_instability * (1.0 if new_w != 0.0 else 0.0)
    return factor


def luma_history_x(hist, cur, exp):
    return cur / exp


def luma_weighted(factor, mvx, mvy, disoc, reactive, shading):
    vel = get4k_velocity(mvx, mvy) / 20.0
    vw = 1.0 - sat(vel)
    w = vw * (1.0 - disoc) * (1.0 - reactive) * (1.0 - shading)
    return factor * w


def instability_adjoint_chain(factor, mvx, mvy, mr, mg, mb, ma):
    """3B-2b-2d：raw 采样 mask → saturate → 加权因子（mask.a 不参与）。"""
    del ma
    return luma_weighted(factor, mvx, mvy, sat(mg), sat(mr), sat(mb))


def rcas_luma2(c):
    return c[2] * 0.5 + (c[0] * 0.5 + c[1])


def rcas_noise_residual(b, d, e, f, h):
    return 0.25 * b + 0.25 * d + 0.25 * f + 0.25 * h - e


def rcas_noise_factor_ref(base_inputs):
    b, d, e, f, h = base_inputs
    b32, d32, e32, f32_, h32 = [f32(v) for v in base_inputs]
    lmax = max(max(b32, max(d32, e32)), max(f32_, h32))
    lmin = min(min(b32, min(d32, e32)), min(f32_, h32))
    lin = recip_lin_base(f32(lmax - lmin))

    def f(x):
        xs = [f32(v) for v in x]
        lmax_x = max(max(xs[0], max(xs[1], xs[2])), max(xs[3], xs[4]))
        lmin_x = min(min(xs[0], min(xs[1], xs[2])), min(xs[3], xs[4]))
        recip = recip_lin_eval(lin, lmax_x - lmin_x)
        res = rcas_noise_residual(x[0], x[1], x[2], x[3], x[4])
        nz = sat(abs(res) * recip)
        return -0.5 * nz + 1.0
    return f


def rcas_ring_lobe_ref(b, d, f, h, cfg, nz):
    # b/d/f/h are 3-tuples
    mn = [min(min(b[i], min(d[i], f[i])), h[i]) for i in range(3)]
    mx = [max(max(b[i], max(d[i], f[i])), h[i]) for i in range(3)]
    peak_cx = 1.0
    peak_cy = -4.0
    hit_min = [mn[i] * (1.0 / (4.0 * mx[i])) for i in range(3)]
    hit_max = [(peak_cx - mx[i]) * (1.0 / (4.0 * mn[i] + peak_cy)) for i in range(3)]
    lobe_c = [max(-hit_min[i], hit_max[i]) for i in range(3)]
    lobe = max(-K_RCAS_LIMIT, min(max(lobe_c[0], max(lobe_c[1], lobe_c[2])), 0.0)) * cfg
    lobe *= nz
    return lobe


def rcas_resolve_ref(base_lobe, b, d, e, f, h):
    denom = f32(f32(4.0 * f32(base_lobe)) + 1.0)
    lin = recip_lin_base(denom)
    rcp = recip_lin_eval(lin, denom)
    lobe = base_lobe
    out = (
        (lobe * b[0] + lobe * d[0] + lobe * h[0] + lobe * f[0] + e[0]) * rcp,
        (lobe * b[1] + lobe * d[1] + lobe * h[1] + lobe * f[1] + e[1]) * rcp,
        (lobe * b[2] + lobe * d[2] + lobe * h[2] + lobe * f[2] + e[2]) * rcp,
    )
    return dot3(SEED3, out)


def make_rcas_resolve_ref(inputs):
    b = inputs[0:3]; d = inputs[3:6]; e = inputs[6:9]
    f = inputs[9:12]; h = inputs[12:15]; lobe = inputs[15]
    lin = recip_lin_base(f32(f32(4.0 * f32(lobe)) + 1.0))

    def ref(x):
        xb = x[0:3]; xd = x[3:6]; xe = x[6:9]
        xf = x[9:12]; xh = x[12:15]; xl = x[15]
        rcp = recip_lin_eval(lin, 4.0 * xl + 1.0)
        out = (
            (xl * xb[0] + xl * xd[0] + xl * xh[0] + xl * xf[0] + xe[0]) * rcp,
            (xl * xb[1] + xl * xd[1] + xl * xh[1] + xl * xf[1] + xe[1]) * rcp,
            (xl * xb[2] + xl * xd[2] + xl * xh[2] + xl * xf[2] + xe[2]) * rcp,
        )
        return dot3(SEED3, out)
    return ref


def make_rcas_filter_ref(inputs):
    b = inputs[0:3]; d = inputs[3:6]; e = inputs[6:9]
    f = inputs[9:12]; h = inputs[12:15]; cfg = inputs[15]
    # 基点线性化两处近似倒数（值/导数都与 Slang 的 `upscaleApproxReciprocalDeriv` 同式）
    bL = [rcas_luma2(c) for c in (b, d, e, f, h)]
    b32, d32, e32, f32_, h32 = [f32(v) for v in bL]
    lmax = max(max(b32, max(d32, e32)), max(f32_, h32))
    lmin = min(min(b32, min(d32, e32)), min(f32_, h32))
    lin_noise = recip_lin_base(f32(lmax - lmin))
    recip_noise_base = recip_lin_eval(lin_noise, f32(lmax - lmin))
    res = rcas_noise_residual(*bL)
    nz_base = sat(abs(res) * recip_noise_base)
    nz_base = -0.5 * nz_base + 1.0
    lobe_base = rcas_ring_lobe_ref(b, d, f, h, cfg, nz_base)
    lin_resolve = recip_lin_base(f32(f32(4.0 * f32(lobe_base)) + 1.0))

    def ref(x):
        cs = [x[0:3], x[3:6], x[6:9], x[9:12], x[12:15]]
        lumas = [rcas_luma2(c) for c in cs]
        lmax_x = max(max(lumas[0], max(lumas[1], lumas[2])),
                     max(lumas[3], lumas[4]))
        lmin_x = min(min(lumas[0], min(lumas[1], lumas[2])),
                     min(lumas[3], lumas[4]))
        recip_noise = recip_lin_eval(lin_noise, lmax_x - lmin_x)
        res = rcas_noise_residual(*lumas)
        nz = sat(abs(res) * recip_noise)
        nz = -0.5 * nz + 1.0
        lobe = rcas_ring_lobe_ref(cs[0], cs[1], cs[3], cs[4], x[15], nz)
        recip_resolve = recip_lin_eval(lin_resolve, 4.0 * lobe + 1.0)
        xb, xd, xe, xf, xh = cs
        out = (
            (lobe * xb[0] + lobe * xd[0] + lobe * xh[0] + lobe * xf[0] + xe[0]) * recip_resolve,
            (lobe * xb[1] + lobe * xd[1] + lobe * xh[1] + lobe * xf[1] + xe[1]) * recip_resolve,
            (lobe * xb[2] + lobe * xd[2] + lobe * xh[2] + lobe * xf[2] + xe[2]) * recip_resolve,
        )
        return dot3(SEED3, out)
    return ref


class ProbeLib:
    N = 16

    def __init__(self, so_path: Path):
        self.lib = ctypes.CDLL(str(so_path))
        fa = ctypes.c_float
        fp = ctypes.POINTER(ctypes.c_float)
        self.sig = [fa] * self.N + [fp] * (self.N + 1)
        self.lib.upscale_probe_bad_grad.argtypes = [fa, fa, fa, fp, fp, fp, fp]
        self.lib.upscale_probe_bad_grad.restype = None
        self.cache = {}

    def probe(self, case_id: int, inputs: list[float]):
        fn = self.cache.get(case_id)
        if fn is None:
            fn = getattr(self.lib, f"upscale_probe_{case_id}")
            fn.argtypes = self.sig
            fn.restype = None
            self.cache[case_id] = fn
        padded = list(inputs) + [0.0] * (self.N - len(inputs))
        xs = [ctypes.c_float(v) for v in padded]
        primal = ctypes.c_float()
        grads = [ctypes.c_float() for _ in range(self.N)]
        fn(*xs, ctypes.byref(primal), *[ctypes.byref(g) for g in grads])
        return primal.value, [g.value for g in grads]

    def bad_grad(self, x, y, z):
        primal = ctypes.c_float()
        g = [ctypes.c_float() for _ in range(3)]
        self.lib.upscale_probe_bad_grad(
            ctypes.c_float(x), ctypes.c_float(y), ctypes.c_float(z),
            ctypes.byref(primal), *[ctypes.byref(v) for v in g])
        return primal.value, [v.value for v in g]

    def chain(self, params: list[float], dropped: bool = False):
        fa = ctypes.c_float
        fp = ctypes.POINTER(ctypes.c_float)
        name = "upscale_probe_chain_dropped" if dropped else "upscale_probe_chain"
        fn = getattr(self.lib, name)
        fn.argtypes = [fa] * 6 + [fp] * 7
        fn.restype = None
        xs = [ctypes.c_float(v) for v in params]
        primal = ctypes.c_float()
        g = [ctypes.c_float() for _ in range(6)]
        fn(*xs, ctypes.byref(primal), *[ctypes.byref(v) for v in g])
        return primal.value, [v.value for v in g]



# ── 阶段 2 全链参数级梯度体检的独立 f64 参考（与 probeFullChain 逐步等价）──────────
CHAIN_PARAMS = [
    ("velocityFactor", "smooth", "accumulate_sharpen: computeBaseAccumulationWeight "
     "saturate(max(0,4Kvelocity*vf/0.5)) interior; min=lerp branch (base>0.15)"),
    ("reactivenessScale", "smooth", "prepare_reactivity: loadReactiveMask×scale → "
     "dilateReactiveMasks max → shadingChange max (pixel A reactive wins) → luma "
     "instability weight / rectifyHistory"),
    ("shadingChangeScale", "smooth", "prepare_reactivity: sampleShadingChange×scale "
     "→ saturate → shadingChange max (pixel B shading wins) → luma weight / rectify"),
    ("accumulationAddedPerFrame", "smooth", "prepare_reactivity: updateAccumulation "
     "saturate(acc+added) interior; frame t+1 accumulation >0.15 & quantize gate open"),
    ("minDisocclusionAccumulation", "smooth", "prepare_reactivity: updateAccumulation "
     "lerp min(minDisocc,acc) kink, min picks minDisocc; quantize gate open"),
    ("sharpness", "smooth", "rcas: rcasConfig=exp2(2*sharp-2) multiplier on ring lobe; "
     "approx reciprocal derivative = deterministic central difference of the forward "
     "approx function (grad_52/grad_54, not stop-grad); lobe interior (-limit<lobe<0)"),
]
CHAIN_BASE = [1.0, 1.0, 1.0, 1.0 / 3.0, -1.0 / 3.0, 0.2]


def chain_max3(v):
    return max(v[0], max(v[1], v[2]))


def chain_clamp(x, lo, hi):
    return max(lo, min(hi, x))


def chain_prepare_color(rgb, exposure):
    return rgb_to_ycocg(tuple(max(0.0, c) * exposure for c in rgb))


def chain_rect_box(c0, c1, w0, w1):
    center = tuple(c0[i] * w0 for i in range(3))
    boxvec = tuple(c0[i] * (c0[i] * w0) for i in range(3))
    aabbmin = tuple(min(c0[i], c1[i]) for i in range(3))
    aabbmax = tuple(max(c0[i], c1[i]) for i in range(3))
    center = tuple(center[i] + c1[i] * w1 for i in range(3))
    boxvec = tuple(boxvec[i] + c1[i] * (c1[i] * w1) for i in range(3))
    weight = w0 + w1
    if abs(weight) <= FP32_MIN:
        weight = 1.0
    center = tuple(center[i] / weight for i in range(3))
    boxvec = tuple(boxvec[i] / weight for i in range(3))
    std = tuple(math.sqrt(abs(boxvec[i] - center[i] * center[i])) for i in range(3))
    return {"boxCenter": center, "boxVec": std, "aabbMin": aabbmin,
            "aabbMax": aabbmax, "fBoxCenterWeight": weight}


def chain_update_lock(lock, shading, reactive, disocclusion, motion, new_lock, phase):
    lifetime_decrease_factor = max(sat(shading), max(reactive, disocclusion))
    lock = max(0.0, lock - lifetime_decrease_factor * 2.0)
    lock_contrib = sat(sat(lock - 1.0) * (2.0 - 1.0))
    attenuated = new_lock * (1.0 - max(shading * 0.0, reactive))
    lock = max(0.0, min(lock + attenuated, 2.0))
    lifetime_decrease = (0.1 / phase) * (1.0 - lifetime_decrease_factor)
    lock = max(0.0, lock - lifetime_decrease)
    # estimatedUvNextFrame = fHrUv - fMotionVector 在 [0,1]^2 内（常量 true）。
    if not (0.0 <= 0.5 - motion[0] <= 1.0 and 0.0 <= 0.5 - motion[1] <= 1.0):
        lock *= 0.0
    return lock, lock_contrib


def chain_rectify(history, box, lock_contrib, luma_factor, accum, f4k, farthest,
                  reactive, shading, disocclusion):
    velocity_factor4k = sat(f4k / 20.0)
    distance_factor = sat(0.75 - farthest / 20.0)
    accumulation_factor = 1.0 - accum
    reactive_factor = reactive ** (1.0 / 2.0)
    shading_factor = shading
    box_scale_t = max(velocity_factor4k, max(distance_factor, max(accumulation_factor,
                  max(reactive_factor, shading_factor))))
    box_scale = lerp(3.0, 1.0, box_scale_t)
    scaled = (box["boxVec"][0] * 1.7 * box_scale, box["boxVec"][1] * box_scale,
              box["boxVec"][2] * box_scale)
    clamped = tuple(max(scaled[i], 1.193e-7) for i in range(3))
    trans = tuple((history[i] - box["boxCenter"][i]) / clamped[i] for i in range(3))
    branch = math.sqrt(sum(x * x for x in trans)) > 1.0
    if branch:
        norm = math.sqrt(sum(x * x for x in trans))
        clamped_hist = tuple(trans[i] / norm for i in range(3))
        final = tuple(clamped_hist[i] * scaled[i] + box["boxCenter"][i] for i in range(3))
        contrib = max(luma_factor, lock_contrib) * accum * (1.0 - disocclusion)
        w = sat(contrib)
        history = tuple(lerp(final[i], history[i], w) for i in range(3))
    return history, branch


def chain_accumulate(history, up_color, up_w, hist_w):
    hist_w = hist_w * (1.0 if hist_w > EPS else 0.0)
    hist_w = max(EPS, hist_w + up_w)
    up = rgb_to_ycocg(tonemap(ycocg_to_rgb(up_color)))
    hist = rgb_to_ycocg(tonemap(ycocg_to_rgb(history)))
    alpha = sat(up_w / hist_w)
    hist = tuple(lerp(hist[i], up[i], alpha) for i in range(3))
    hist = ycocg_to_rgb(hist)
    return inverse_tonemap(hist)


def chain_rcas_luma2(c):
    return c[2] * 0.5 + (c[0] * 0.5 + c[1])


def chain_rcas_stops(b, d, e, f, h, cfg):
    cs = [b, d, e, f, h]
    lumas = [chain_rcas_luma2(c) for c in cs]
    res = 0.25 * lumas[0] + 0.25 * lumas[1] + 0.25 * lumas[3] + 0.25 * lumas[4] - lumas[2]
    lin_noise = recip_lin_base(max(lumas) - min(lumas))
    recip_noise = recip_lin_eval(lin_noise, max(lumas) - min(lumas))
    nz = sat(abs(res) * recip_noise)
    nz = -0.5 * nz + 1.0
    lobe = rcas_ring_lobe_ref(b, d, f, h, cfg, nz)
    lin_resolve = recip_lin_base(f32(f32(4.0 * f32(lobe)) + 1.0))
    return lin_noise, lin_resolve


def chain_rcas_filter_frozen(b, d, e, f, h, cfg, stops):
    lin_noise, lin_resolve = stops
    cs = [b, d, e, f, h]
    lumas = [chain_rcas_luma2(c) for c in cs]
    lmax = max(lumas)
    lmin = min(lumas)
    res = 0.25 * lumas[0] + 0.25 * lumas[1] + 0.25 * lumas[3] + 0.25 * lumas[4] - lumas[2]
    recip_noise = recip_lin_eval(lin_noise, lmax - lmin)
    nz = sat(abs(res) * recip_noise)
    nz = -0.5 * nz + 1.0
    lobe = rcas_ring_lobe_ref(b, d, f, h, cfg, nz)
    recip_resolve = recip_lin_eval(lin_resolve, 4.0 * lobe + 1.0)
    return tuple((lobe * b[i] + lobe * d[i] + lobe * h[i] + lobe * f[i] + e[i])
                 * recip_resolve for i in range(3))


def chain_rcas_cfg(sharpness):
    remapped = (-2.0 * sharpness) + 2.0
    return 2.0 ** (-remapped)


def chain_forward(params, base_stops=None):
    """返回 (scalar, stops_used, diag)。base_stops=None 时按当前输入计算冻结值（基点/前向）。"""
    vf, rs, scs, added, min_disocc, sharpness = params
    input_color = (0.8, 0.6, 0.4)
    current_luma = rgb_to_luma(tuple(max(0.0, c) for c in input_color))
    view_depth = (900.0 / (0.35 - 0.05)) * 1.0
    motion = (0.00008, 0.00005)
    vel4k = get4k_velocity(*motion)
    log_luma = max(EPS, math.log(current_luma))
    smoothed = prev = 1e5
    if prev < 1e4:
        smoothed = max(0.0, prev + (log_luma - prev) * (1.0 - math.exp(-0.0166)))
    else:
        smoothed = log_luma
    exposure = auto_exposure_from_lavg(smoothed)
    farthest = chain_rcas_luma2((0.0, 2250.25 / 2.0, 0.0))  # 占位，下面覆盖
    farthest = (2250.0 + 2255.0 + 2245.0 + 2251.0) / 4.0
    cur_val = exposure
    prev_val = 0.65 * exposure
    cur_set = [cur_val] * 5
    prev_set = [prev_val] * 5
    raw_diff = compute_min_difference(cur_set, prev_set)
    shading_sample = abs(raw_diff * sign(raw_diff))
    shading_info = [shading_sample, shading_sample * 0.6, shading_sample * 0.3]
    shading_raw = 0.0
    for v in shading_info:
        if v > 0.0:
            shading_raw = max(shading_raw, v) * 1.0
    disocclusion = sat(1.0 - sat((view_depth * 0.0003) / 1.0) / 1.0)
    md = ((1.0 - sat(0.05 / vel4k)) * min_div_max(1.5, 2.0, 0.0)
          * sat(vel4k / 10.0))
    final_reactive = max(md, 0.001)
    luma_scale = current_luma * exposure
    hist_inst = (0.9 * luma_scale, 0.96 * luma_scale, 0.54 * luma_scale,
                 0.36 * luma_scale)
    luma_factor = luma_instability_factor(hist_inst, luma_scale, exposure)

    base_stops_local = None if base_stops is None else list(base_stops)
    total = 0.0
    diag = {"exposure": exposure, "farthest": farthest, "shadingRaw": shading_raw,
            "disocclusion": disocclusion, "motionDivergence": md,
            "velocity4K": vel4k, "lumaFactor": luma_factor, "pixels": {}}
    for name, center_reactive in (("A", 0.4), ("B", 0.1)):
        dilated = max(center_reactive * rs, (center_reactive * 0.25) * rs)
        computed_shading = sat(shading_raw * scs)
        shading_change = sat(max(dilated, computed_shading))
        luma_weight = luma_weighted(luma_factor, motion[0], motion[1], disocclusion,
                                    final_reactive, shading_change)
        upd_t = update_accumulation_pure(0.8, shading_change, disocclusion, added,
                                         min_disocc)
        upd2 = update_accumulation_pure(upd_t[1], shading_change, disocclusion, added,
                                        min_disocc)
        accum_raw = upd2[0]
        gate = 1.0 if round(accum_raw * 100.0) > 1.0 else 0.0
        accum_gated = sat(accum_raw * gate)
        base = chain_base_acc_weight(accum_gated, vel4k, vf)
        lock, lock_contrib = chain_update_lock(0.5, shading_change, final_reactive,
                                               disocclusion, motion, 0.2, 32.0)
        prep = chain_prepare_color(input_color, exposure)
        p1 = tuple(prep[i] * 0.90 + (0.004, 0.002, -0.001)[i] for i in range(3))
        p2 = tuple(prep[i] * 1.10 + (-0.003, 0.001, 0.002)[i] for i in range(3))
        p3 = tuple(prep[i] * 0.95 + (0.002, -0.002, 0.001)[i] for i in range(3))
        ws = [lanczos2(-1.0 - 0.37), lanczos2(-0.37), lanczos2(1.0 - 0.37),
              lanczos2(2.0 - 0.37)]
        wsum = sum(ws)
        lres = tuple((ws[0] * prep[i] + ws[1] * p1[i] + ws[2] * p2[i] + ws[3] * p3[i])
                     / wsum for i in range(3))
        kernel_max = 1.99
        kernel_bias = min(kernel_max, 1.0 + (1.0 / 0.5 - 1.0))
        offx, offy = 0.1 * kernel_bias, -0.2 * kernel_bias
        x2 = min(offx * offx + offy * offy, 4.0)
        lanczos_w = lanczos2_approx_sq_noclamp(x2)
        up_w = lanczos_w * 0.1
        box = chain_rect_box(prep, tuple(prep[i] + (0.01, 0.02, -0.01)[i]
                                         for i in range(3)), 1.0, 0.5)
        hist_rgb = tuple(c * exposure for c in (1.5, 0.6, 0.25))
        history = rgb_to_ycocg(hist_rgb)
        history, rect_branch = chain_rectify(history, box, lock_contrib, luma_weight,
                                             accum_gated, vel4k, farthest,
                                             final_reactive, shading_change, disocclusion)
        history = chain_accumulate(history, lres, up_w, base)
        history = tuple(max(0.0, c / exposure) for c in history)
        rcas_color = tuple(c * exposure for c in history)
        e = rcas_color
        bcol = tuple(e[i] + (0.03, 0.01, -0.01)[i] for i in range(3))
        dcol = tuple(e[i] + (-0.02, 0.02, 0.01)[i] for i in range(3))
        fcol = tuple(e[i] + (0.01, -0.02, 0.03)[i] for i in range(3))
        hcol = tuple(e[i] + (-0.01, -0.01, 0.01)[i] for i in range(3))
        cfg = chain_rcas_cfg(sharpness)
        local_stops = chain_rcas_stops(bcol, dcol, e, fcol, hcol, cfg)
        global_idx = 0 if name == "A" else 1
        if base_stops is not None:
            stops_used = base_stops_local[global_idx]
        else:
            stops_used = local_stops
            if base_stops_local is None:
                base_stops_local = []
            base_stops_local.append(local_stops)
        filt = chain_rcas_filter_frozen(bcol, dcol, e, fcol, hcol, cfg, stops_used)
        total += dot3(SEED3, filt)
        lumas_diag = [chain_rcas_luma2(c) for c in (bcol, dcol, e, fcol, hcol)]
        recip_noise_diag = recip_lin_eval(stops_used[0], max(lumas_diag) - min(lumas_diag))
        diag["pixels"][name] = {
            "dilatedReactive": dilated, "computedShading": computed_shading,
            "shadingChange": shading_change, "lumaWeight": luma_weight,
            "accumRaw": accum_raw, "accumGate": gate, "accumGated": accum_gated,
            "historyWeight": base, "lock": lock, "lockContribution": lock_contrib,
            "rectifyBranch": rect_branch, "rcasConfig": cfg,
            "lobe": rcas_ring_lobe_ref(bcol, dcol, fcol, hcol, cfg,
                                       (sat(abs(0.25 * lumas_diag[0]
                                                + 0.25 * lumas_diag[1]
                                                + 0.25 * lumas_diag[3]
                                                + 0.25 * lumas_diag[4]
                                                - lumas_diag[2])
                                           * recip_noise_diag) * -0.5 + 1.0)),
        }
    return total, base_stops_local, diag


def chain_base_acc_weight(accumulation, velocity, velocity_factor):
    base = accumulation
    t = sat(max(0.0, (velocity * velocity_factor) / 0.5))
    return min(base, lerp(base, 0.15, t))


def kernel_bias_chain_value(velocity_factor, accumulation, velocity_4k, disocclusion,
                            shading_change, downscale_factor_x):
    """3B-2b-2a：pass 7 下沉链独立 f64 参考（无纹理代表输入，同 probeKernelBiasChain）。"""
    hist_w = base_acc_weight(accumulation, velocity_4k, velocity_factor)
    kernel_bias_max = min(1.99, 1.0 + (1.0 / downscale_factor_x - 1.0))
    kernel_bias_min = max(1.0, (1.0 + kernel_bias_max) * 0.3)
    kernel_bias_weight = min(1.0 - disocclusion * 0.5,
                             min(1.0 - shading_change, sat(hist_w * 5.0)))
    kernel_bias = lerp(kernel_bias_min, kernel_bias_max, kernel_bias_weight)
    sample_color = (0.8, 0.6, 0.4)
    sample_weight = 1.0 * upsample_lanczos_weight(0.1, -0.2, kernel_bias)
    up_color = tuple(sample_color[i] * sample_weight for i in range(3))
    up_w = sample_weight
    box = chain_rect_box(sample_color, (0.81, 0.62, 0.39), 1.0, 0.5)
    up_w = up_w * (1.0 if up_w > EPS else 0.0)
    if up_w > EPS:
        up_color = tuple(c / up_w for c in up_color)
        up_w *= 0.04625  # kAverageLanczosWeightPerFrame = 0.74 / 16
        up_color = tuple(max(box["aabbMin"][i], min(up_color[i], box["aabbMax"][i]))
                         for i in range(3))
    history = rgb_to_ycocg((1.5, 0.6, 0.25))
    return accumulate_color_value(up_color, up_w, history, hist_w)


def make_chain_ref(base_params):
    _, stops, _ = chain_forward(base_params, None)
    frozen = [tuple(s) for s in stops]

    def ref(x):
        return chain_forward(x, frozen)[0]
    return ref, frozen


CHAIN_PRIMAL_ATOL = 2e-5
CHAIN_PRIMAL_RTOL = 3e-4
CHAIN_GRAD_ATOL = 1e-5
CHAIN_GRAD_RTOL = 1e-3
CHAIN_NONZERO_ATOL = 1e-6


def eval_chain(probe: ProbeLib, dropped: bool = False) -> dict:
    """全链参数级梯度体检：bwd_diff 解析梯度 vs 独立 f64 参考中心差分。"""
    ref, _stops = make_chain_ref(CHAIN_BASE)
    primal_s, grads_s = probe.chain(CHAIN_BASE, dropped=dropped)
    primal_r = ref(CHAIN_BASE)
    _, _, diag = chain_forward(CHAIN_BASE, _stops)
    p_abs = abs(primal_s - primal_r)
    p_lim = CHAIN_PRIMAL_ATOL + CHAIN_PRIMAL_RTOL * max(1.0, abs(primal_r))
    p_ok = p_abs <= p_lim
    rows = []
    all_ok = p_ok
    for i, (name, cls, note) in enumerate(CHAIN_PARAMS):
        h = max(1e-7, abs(CHAIN_BASE[i]) * 1e-5)
        xp = list(CHAIN_BASE); xp[i] += h
        xm = list(CHAIN_BASE); xm[i] -= h
        fd = (ref(xp) - ref(xm)) / (2.0 * h)
        g_abs = abs(grads_s[i] - fd)
        g_rel = g_abs / max(1e-6, abs(fd))
        lim = CHAIN_GRAD_ATOL + CHAIN_GRAD_RTOL * abs(fd)
        ok = g_abs <= lim
        nonzero = abs(grads_s[i]) > CHAIN_NONZERO_ATOL
        all_ok = all_ok and ok
        rows.append({
            "name": name, "class": cls, "gates": note, "value": CHAIN_BASE[i],
            "h": h, "analytic": grads_s[i], "fd": fd,
            "absErr": g_abs, "relErr": g_rel, "limit": lim, "ok": ok,
            "nonzero": nonzero, "firstPhaseTrainable": True,
        })
    zero_grad = [r["name"] for r in rows if not r["nonzero"]]
    return {
        "name": "chain_dropped" if dropped else "full_chain_8pass",
        "coverage": [
            "1 prepare_inputs: getViewSpaceDepthInMeters / reconstructedDepthMvPxThreshold / "
            "get4KVelocity / rgbToLuma",
            "2 luma_pyramid: logLumaClamped / smoothAutoExposureLogLuma / "
            "autoExposureFromLavg / spdReduce4",
            "3 shading_change_pyramid: sortSet / computeMinimumDifference",
            "4 shading_change: shadingChangeSample / shadingChangeValue",
            "5 prepare_reactivity: disocclusionSaturate / motionDivergenceFactor / "
            "updateAccumulationPure",
            "6 luma_instability: computeLumaInstabilityFactor / weightedFactor",
            "7 accumulate_sharpen: prepareColor / lanczos2Resample / maxKernelWeight / "
            "upsampleLanczosWeight / rectificationBox / updateLockStatus / "
            "baseAccumulationWeight / rectifyHistory / accumulateColorAndWeight",
            "8 rcas: rcasConfig(sharpness) / rcasFilterColors",
        ],
        "primalSlang": primal_s, "primalRef": primal_r,
        "primalAbsErr": p_abs, "primalLimit": p_lim, "primalOk": p_ok,
        "params": rows,
        "allPass": all_ok,
        "allNonzero": not zero_grad,
        "zeroGradientParams": zero_grad,
        "nonDifferentiableParams": [
            {"name": "enableSharpening", "class": "hardGate",
             "reason": "host bool：RCAS dispatch 组数 0/1，不在可微数学链上（非首期训练）"},
            {"name": "(shader constants / binding / storage quantization / no_diff points)",
             "class": "见固定梯度表",
             "reason": "逐条登记在 docs/FSR纳入自身_规范.md §3.4；"
                       "本链内 rcas 两处近似倒数走实际前向函数的确定性中心差分导数"
                       "（grad_52/grad_54，非整函数 stop-grad），显式 no_diff stop-grad "
                       "冻结的是 updateAccumulation 的 round 量化门"},
        ],
        "diagnostics": diag,
    }


def build_cases():
    cases = []

    def add(case_id, name, inputs, n_grads, ref, p_tol=(2e-5, 3e-4), g_tol=(2e-4, 3e-3)):
        cases.append({
            "id": case_id, "name": name, "inputs": list(inputs),
            "n_grads": n_grads, "ref": ref,
            "primal_atol": p_tol[0], "primal_rtol": p_tol[1],
            "grad_atol": g_tol[0], "grad_rtol": g_tol[1],
        })

    add(0, "rgb_to_luma", [0.2, 0.4, 0.7], 3,
        lambda x: rgb_to_luma(x))
    add(1, "perceived_luma", [0.3, 0.5, 0.8], 3,
        lambda x: perceived_luma(x))
    add(2, "view_space_depth_meters", [0.35, 0.05, 900.0, 100.0], 4,
        lambda x: view_depth_meters(x[0], x[1], x[2], x[3]))
    add(3, "depth_mv_px_threshold", [42.0], 1,
        lambda x: depth_threshold(x[0]))
    add(4, "get4k_velocity", [0.004, -0.002], 2,
        lambda x: get4k_velocity(x[0], x[1]))
    add(5, "min_divided_by_max", [2.0, 5.0, 0.5], 3,
        lambda x: min_div_max(x[0], x[1], x[2]))
    add(6, "auto_exposure_from_lavg", [-1.0], 1,
        lambda x: auto_exposure_from_lavg(x[0]))
    add(7, "log_luma_clamped", [0.35], 1,
        lambda x: log_luma_clamped(x[0]))
    add(8, "smooth_auto_exposure_log_luma", [1.5, 1.2, 0.016], 3,
        lambda x: smooth_log_luma(x[0], x[1], x[2]))
    add(9, "rgb_to_ycocg", [0.2, 0.4, 0.7], 3,
        lambda x: dot3(SEED3, rgb_to_ycocg(x)))
    add(10, "ycocg_to_rgb", [0.2, -0.1, 0.3], 3,
        lambda x: dot3(SEED3, ycocg_to_rgb(x)))
    add(11, "tonemap", [0.2, 0.5, 0.8], 3,
        lambda x: dot3(SEED3, tonemap(x)))
    add(12, "inverse_tonemap", [0.2, 0.5, 0.8], 3,
        lambda x: dot3(SEED3, inverse_tonemap(x)))
    add(13, "lanczos2_no_clamp", [0.7], 1,
        lambda x: lanczos2_noclamp(x[0]))
    add(14, "lanczos2", [0.7], 1,
        lambda x: lanczos2(x[0]))
    add(15, "lanczos2_approx_sq", [1.2], 1,
        lambda x: lanczos2_approx_sq(x[0]))
    add(16, "upsample_lanczos_weight", [0.13, -0.27, 1.4], 3,
        lambda x: upsample_lanczos_weight(x[0], x[1], x[2]))
    add(17, "clamp_uv", [0.33, 0.47], 2,
        lambda x: SEED2[0] * clamp_uv(x)[0] + SEED2[1] * clamp_uv(x)[1])
    add(18, "bilinear_weights", [0.33, 0.47], 2,
        lambda x: sum(SEED4[i] * bilinear_weights(x)[i] for i in range(4)))
    add(19, "rectification_box", [0.2, 0.4, 0.6, 0.5, 0.3, 0.7, 1.0, 0.6], 8,
        lambda x: rect_box_value(x[0:3], x[3:6], x[6], x[7]))
    add(20, "base_accumulation_weight", [0.6, 0.05, 1.0], 3,
        lambda x: base_acc_weight(x[0], x[1], x[2]))
    add(21, "accumulate_color_and_weight", [0.25, 0.35, 0.45, 0.3, 0.5, 0.4, 0.3, 0.6], 8,
        lambda x: accumulate_color_value(x[0:3], x[3], x[4:7], x[7]))
    add(22, "lanczos2_resample", [0.2, 0.35, 0.5, 0.65, 0.37], 5,
        lambda x: lanczos2_resample_x(x[0], x[1], x[2], x[3], x[4]))
    add(23, "update_accumulation_pure", [0.5, 0.2, 0.3, 0.05, 0.1], 5,
        lambda x: update_accumulation_pure(x[0], x[1], x[2], x[3], x[4])[0])
    add(24, "shading_change_sample", [0.3, -0.7], 2,
        lambda x: abs(x[0] * x[1]))
    add(25, "shading_change_value", [0.12, 0.34, 0.21, 1.0], 4,
        lambda x: shading_change_value(x[0], x[1], x[2], x[3]))
    add(26, "compute_minimum_difference",
        [0.10, 0.22, 0.41, 0.63, 0.88, 0.12, 0.25, 0.44, 0.59, 0.91], 10,
        lambda x: compute_min_difference(x[0:5], x[5:10]))
    add(27, "luma_instability_factor", [0.55, 1.2, 0.2, 0.5, 0.4, 0.3], 6,
        lambda x: luma_instability_factor((x[2], x[3], x[4], x[5]), x[0], x[1]))
    add(28, "luma_instability_history_x", [0.55, 1.2, 0.2, 0.5, 0.4, 0.3], 6,
        lambda x: luma_history_x((x[2], x[3], x[4], x[5]), x[0], x[1]))
    add(29, "luma_instability_weighted", [0.7, 0.004, 0.002, 0.1, 0.2, 0.3], 6,
        lambda x: luma_weighted(x[0], x[1], x[2], x[3], x[4], x[5]))
    add(30, "rcas_luma2", [0.3, 0.5, 0.7], 3,
        lambda x: rcas_luma2(x))
    add(31, "rcas_noise_residual", [0.4, 0.5, 0.3, 0.6, 0.2], 5,
        lambda x: rcas_noise_residual(*x))
    nf_ref = rcas_noise_factor_ref([0.4, 0.5, 0.3, 0.6, 0.2])
    add(32, "rcas_noise_factor", [0.4, 0.5, 0.3, 0.6, 0.2], 5, nf_ref)
    add(33, "rcas_ring_lobe",
        [0.5, 0.2, 0.4, 0.3, 0.6, 0.1, 0.4, 0.3, 0.5, 0.2, 0.5, 0.3, 0.8, 0.7], 14,
        lambda x: rcas_ring_lobe_ref(x[0:3], x[3:6], x[6:9], x[9:12], x[12], x[13]))
    res_inputs = [0.5, 0.2, 0.4, 0.3, 0.6, 0.1, 0.4, 0.4, 0.4, 0.4, 0.3, 0.5, 0.2, 0.5, 0.3, -0.05]
    add(34, "rcas_resolve", res_inputs, 16, make_rcas_resolve_ref(res_inputs))
    filt_inputs = [0.5, 0.2, 0.4, 0.3, 0.6, 0.1, 0.4, 0.4, 0.4, 0.4, 0.3, 0.5, 0.2, 0.5, 0.3, 0.8]
    add(35, "rcas_filter_colors", filt_inputs, 16, make_rcas_filter_ref(filt_inputs))
    # 3B-2b-2a：pass 7 下沉链（velocityFactor → fHistoryWeight → kernelBias → Lanczos →
    # upsample 累加/finalize → accumulateColorAndWeight → 输出），无纹理代表输入。
    add(36, "kernel_bias_chain",
        [0.3, 0.16, 0.4, 0.1, 0.1, 0.6], 6,
        lambda x: kernel_bias_chain_value(x[0], x[1], x[2], x[3], x[4], x[5]),
        p_tol=(2e-5, 3e-4), g_tol=(2e-4, 3e-3))
    # 3B-2b-2d：pass6 adjoint 的 mask 通道链（raw mask.rgba → saturate → 加权因子）。
    add(37, "instability_adjoint_chain",
        [0.7, 0.004, 0.002, 0.2, 0.1, 0.3, 0.5], 7,
        lambda x: instability_adjoint_chain(x[0], x[1], x[2], x[3], x[4], x[5], x[6]))
    return cases


def eval_case(probe: ProbeLib, c: dict) -> dict:
    x = c["inputs"]
    ref = c["ref"]
    primal_s, grads_s = probe.probe(c["id"], x)
    primal_r = ref(x)
    p_abs = abs(primal_s - primal_r)
    p_lim = c["primal_atol"] + c["primal_rtol"] * max(1.0, abs(primal_r))
    p_ok = p_abs <= p_lim

    rows = []
    worst_abs = 0.0
    worst_rel = 0.0
    grads_ok = True
    for i in range(c["n_grads"]):
        h = max(1e-7, abs(x[i]) * 1e-5)
        xp = list(x); xp[i] += h
        xm = list(x); xm[i] -= h
        fd = (ref(xp) - ref(xm)) / (2.0 * h)
        g_abs = abs(grads_s[i] - fd)
        g_rel = g_abs / max(1.0, abs(fd))
        lim = c["grad_atol"] + c["grad_rtol"] * max(1.0, abs(fd))
        ok = g_abs <= lim
        grads_ok = grads_ok and ok
        worst_abs = max(worst_abs, g_abs)
        worst_rel = max(worst_rel, g_rel)
        rows.append({
            "input": i, "h": h, "analytic": grads_s[i], "fd": fd,
            "absErr": g_abs, "relErr": g_rel, "limit": lim, "ok": ok,
        })
    return {
        "id": c["id"], "name": c["name"], "inputs": x,
        "primalSlang": primal_s, "primalRef": primal_r,
        "primalAbsErr": p_abs, "primalLimit": p_lim, "primalOk": p_ok,
        "maxGradAbsErr": worst_abs, "maxGradRelErr": worst_rel,
        "gradsOk": grads_ok, "pass": bool(p_ok and grads_ok),
        "grads": rows,
    }


def compile_probe(slangc: Path, include_dirs: list[Path], suffix: str, log: list[str]):
    cpp = OUT_DIR / f"upscale_grad_probe{suffix}.cpp"
    raw_cpp = OUT_DIR / f"upscale_grad_probe{suffix}.raw.cpp"
    so = OUT_DIR / f"libupscale_grad_probe{suffix}.so"
    cmd = [str(slangc), str(PROBE_SRC), "-target", "cpp"]
    for d in include_dirs:
        cmd += ["-I", str(d)]
    cmd += ["-o", str(raw_cpp)]
    p = run(cmd, log)
    if p.returncode != 0:
        return None, None, p
    try:
        text, prelude_dir = normalize_prelude(raw_cpp.read_text(encoding="utf-8"), slangc)
    except Exception as exc:  # noqa: BLE001 - 明确报错归因到 prelude 归一化
        log.append(f"normalize_prelude ERROR: {exc}")
        fail(f"prelude 归一化失败：{exc}")
    cpp.write_text(text, encoding="utf-8")
    cxx = shutil.which("g++") or shutil.which("c++") or shutil.which("clang++")
    if not cxx:
        fail("找不到 C++ 编译器（g++/c++/clang++）")
    cmd2 = [cxx, "-std=c++17", "-O2", "-fPIC", "-shared",
            "-I", str(prelude_dir), str(cpp), "-o", str(so)]
    p2 = run(cmd2, log)
    return so, p2, p


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    log: list[str] = []
    slangc = find_slangc()
    ver = subprocess.run([str(slangc), "-version"], text=True, capture_output=True)
    ver_line = (ver.stdout or ver.stderr or "").strip().splitlines()
    print(f"slangc: {slangc}（version {(ver_line[0].strip() if ver_line else 'unknown')}）")
    flags = read_slang_flags()

    # 1. 反向入口编译门（SPIR-V，本仓 SLANG_FLAGS）
    cmd = [str(slangc), str(ENTRY_SRC), *flags,
           "-I", str(KDX_SHADERS), "-I", str(GRAD_DIR), "-o", str(SPV_OUT)]
    p_spv = run(cmd, log)
    spv_ok = p_spv.returncode == 0 and SPV_OUT.exists()
    spv_sha = hashlib.sha256(SPV_OUT.read_bytes()).hexdigest() if spv_ok else ""
    print(f"反向入口 SPIR-V 编译: {'OK' if spv_ok else 'FAIL'} -> {SPV_OUT} "
          f"({SPV_OUT.stat().st_size if SPV_OUT.exists() else 0} B, sha={spv_sha[:16]})")
    if not spv_ok:
        print((p_spv.stdout or "") + (p_spv.stderr or ""))
        COMPILE_LOG.write_text("\n".join(log) + "\n")
        return 1

    # 2. CPU 探针编译 + 梯度对拍
    so, p_cpp, p_slang_cpp = compile_probe(
        slangc, [KDX_SHADERS, GRAD_DIR], "", log)
    if so is None:
        failed = p_cpp or p_slang_cpp
        print((failed.stdout or "") + (failed.stderr or ""))
        COMPILE_LOG.write_text("\n".join(log) + "\n")
        return 1
    probe = ProbeLib(so)
    cases = build_cases()
    results = []
    for c in cases:
        r = eval_case(probe, c)
        results.append(r)
        status = "PASS" if r["pass"] else "FAIL"
        print(f"{r['id']:>2} {r['name']:<32} {status}  primal_err={r['primalAbsErr']:.3e}"
              f" (lim {r['primalLimit']:.1e})  max_grad_abs={r['maxGradAbsErr']:.3e}"
              f" max_grad_rel={r['maxGradRelErr']:.3e}")
    all_pass = all(r["pass"] for r in results)

    # 2a. 3B-2b-2a 下沉链非零/有限锚：case 36 梯度全有限、velocityFactor 梯度非零。
    r36 = next(r for r in results if r["id"] == 36)
    g36 = [row["analytic"] for row in r36["grads"]]
    kbc_finite = math.isfinite(r36["primalSlang"]) and all(math.isfinite(v) for v in g36)
    kbc_nonzero_count = sum(1 for v in g36 if abs(v) > 1e-9)
    kbc_ok = bool(kbc_finite and abs(g36[0]) > 1e-9 and kbc_nonzero_count >= 4)
    print(f"3B-2b-2a kernel_bias_chain: finite={kbc_finite} "
          f"velocityFactor_grad={g36[0]:+.6e} nonzero_grads={kbc_nonzero_count}/6 -> "
          f"{'OK' if kbc_ok else 'FAIL'}")

    # 2b. 3B-2b-2d pass6 mask 邻接链锚：mask.r/g/b 梯度非零、mask.a 梯度恒 0（不参与）。
    r37 = next(r for r in results if r["id"] == 37)
    g37 = [row["analytic"] for row in r37["grads"]]
    iac_finite = math.isfinite(r37["primalSlang"]) and all(math.isfinite(v) for v in g37)
    iac_mask_nonzero = all(abs(g37[i]) > 1e-9 for i in (3, 4, 5))
    iac_mask_a_zero = g37[6] == 0.0
    iac_ok = bool(iac_finite and iac_mask_nonzero and iac_mask_a_zero)
    print(f"3B-2b-2d instability_adjoint_chain: finite={iac_finite} "
          f"mask_grads=({g37[3]:+.6e},{g37[4]:+.6e},{g37[5]:+.6e}) "
          f"mask_a_grad={g37[6]:+.1e} -> {'OK' if iac_ok else 'FAIL'}")

    # 3. 反锚①：故意坏梯度必须 FAIL（同 case 0 容差）
    case0 = next(c for c in cases if c["id"] == 0)
    bp, bg = probe.bad_grad(case0["inputs"][0], case0["inputs"][1], case0["inputs"][2])
    ref0 = case0["ref"]
    fd0 = []
    for i in range(3):
        x = case0["inputs"]
        h = max(1e-7, abs(x[i]) * 1e-5)
        xp = list(x); xp[i] += h
        xm = list(x); xm[i] -= h
        fd0.append((ref0(xp) - ref0(xm)) / (2.0 * h))
    bad_err = max(abs(bg[i] - fd0[i]) for i in range(3))
    bad_lim = case0["grad_atol"] + case0["grad_rtol"] * max(1.0, max(abs(v) for v in fd0))
    bad_grad_detected = bad_err > bad_lim
    print(f"反锚① 坏梯度(seed×1.5): max_err={bad_err:.3e} > lim={bad_lim:.3e} -> "
          f"{'DETECTED' if bad_grad_detected else 'MISSED'}")

    # 3b. 反锚②：临时副本篡改 upscale_common 后重编探针，case 0 必须 FAIL
    mut_dir = OUT_DIR / "mut_src"
    mut_dir.mkdir(parents=True, exist_ok=True)
    common_src = (KDX_SHADERS / "upscale_common.slang").read_text()
    needle = "return dot(linearRgb, kRgbToLumaWeights);"
    if needle not in common_src:
        fail("反锚② 找不到 upscaleRgbToLuma 注入点（源码已漂移）")
    mutated = common_src.replace(needle, "return dot(linearRgb, kRgbToLumaWeights) * 1.01;", 1)
    (mut_dir / "upscale_common.slang").write_text(mutated)
    so_mut, p_mut, _ = compile_probe(slangc, [mut_dir, KDX_SHADERS, GRAD_DIR], "_mut", log)
    mutation_detected = False
    mut_detail = {}
    if so_mut is not None:
        pm = ProbeLib(so_mut)
        rm = eval_case(pm, case0)
        mut_detail = {"pass": rm["pass"], "primalAbsErr": rm["primalAbsErr"],
                      "maxGradAbsErr": rm["maxGradAbsErr"]}
        mutation_detected = not rm["pass"]
    else:
        mut_detail = {"compileOk": False}
    print(f"反锚② 函数篡改(upscaleRgbToLuma×1.01): "
          f"{'DETECTED' if mutation_detected else 'MISSED'} {mut_detail}")

    # 2b. 阶段 2 全链参数级梯度体检（5 旋钮 + sharpness，8 pass 数学链）
    chain = eval_chain(probe)
    for r in chain["params"]:
        print(f"chain {r['name']:<28} {'PASS' if r['ok'] else 'FAIL'} "
              f"analytic={r['analytic']:+.6e} fd={r['fd']:+.6e} "
              f"absErr={r['absErr']:.3e} (lim {r['limit']:.1e}) "
              f"nonzero={'yes' if r['nonzero'] else 'NO'}")
    print(f"chain primal: slang={chain['primalSlang']:.9g} ref={chain['primalRef']:.9g} "
          f"absErr={chain['primalAbsErr']:.3e} (lim {chain['primalLimit']:.1e}) "
          f"-> {'PASS' if chain['primalOk'] else 'FAIL'}")
    print(f"chain allPass={chain['allPass']} allNonzero={chain['allNonzero']} "
          f"zeroGradientParams={chain['zeroGradientParams']}")

    # 3c. 反锚③：篡改 accumulate 数学前向式（低速累积 0.15 分支的除以 0.5 → 0.6），
    #     全链体检必须 FAIL（改前向式必红）。
    mut_chain_dir = OUT_DIR / "mut_chain_src"
    mut_chain_dir.mkdir(parents=True, exist_ok=True)
    accumulate_src = (KDX_SHADERS / "upscale_math_accumulate.slang").read_text()
    acc_needle = "(params.f4KVelocity * velocityFactor) / 0.5"
    if acc_needle not in accumulate_src:
        fail("反锚③ 找不到 computeBaseAccumulationWeight 注入点（源码已漂移）")
    acc_mutated = accumulate_src.replace(acc_needle,
                                         "(params.f4KVelocity * velocityFactor) / 0.6", 1)
    (mut_chain_dir / "upscale_math_accumulate.slang").write_text(acc_mutated)
    so_chain_mut, p_cmut, _ = compile_probe(
        slangc, [mut_chain_dir, KDX_SHADERS, GRAD_DIR], "_chain_mut", log)
    chain_mutation_detected = False
    chain_mutation_detail = {}
    if so_chain_mut is not None:
        pcm = ProbeLib(so_chain_mut)
        rcm = eval_chain(pcm)
        failing = [r["name"] for r in rcm["params"] if not r["ok"]]
        chain_mutation_detail = {"allPass": rcm["allPass"],
                                 "primalAbsErr": rcm["primalAbsErr"],
                                 "failingParams": failing}
        chain_mutation_detected = not rcm["allPass"]
    else:
        chain_mutation_detail = {"compileOk": False}
    print(f"反锚③ 全链前向篡改(accumulate 0.5→0.6): "
          f"{'DETECTED' if chain_mutation_detected else 'MISSED'} "
          f"{chain_mutation_detail}")

    # 3d. 反锚④：模拟"去掉一刀梯度"（velocity_factor 的 adjoint 丢失, g0=0），
    #     全链检具必须 FAIL（不能静默通过）。
    chain_dropped = eval_chain(probe, dropped=True)
    dropped_failing = [r["name"] for r in chain_dropped["params"] if not r["ok"]]
    chain_dropped_detected = (not chain_dropped["allPass"]
                              and "velocityFactor" in dropped_failing)
    print(f"反锚④ 全链去一刀梯度(velocityFactor g=0): "
          f"{'DETECTED' if chain_dropped_detected else 'MISSED'} "
          f"failingParams={dropped_failing}")

    # 4. 常驻 bug 探针（跨模块 bwd_diff 间接链；按当前 slangc 版本断言 + 反锚）
    probe_script = ROOT / "tools" / "slang_bwd_diff_probe.py"
    p_bug = run([sys.executable, str(probe_script), "--slangc", str(slangc)], log)
    if p_bug.stdout:
        print(p_bug.stdout.rstrip())
    if p_bug.stderr:
        print(p_bug.stderr.rstrip(), file=sys.stderr)
    bug_probe_ok = p_bug.returncode == 0
    bug_summary_path = ROOT / "build" / "upstream_slang_bwd_diff" / "probe_summary.json"
    bug_summary = {}
    if bug_summary_path.is_file():
        try:
            bug_summary = json.loads(bug_summary_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
            bug_summary = {}

    COMPILE_LOG.write_text("\n".join(log) + "\n")
    report = {
        "slangFlags": flags,
        "spirv": {"path": str(SPV_OUT.relative_to(ROOT)), "bytes": SPV_OUT.stat().st_size,
                  "sha256": spv_sha, "rc": p_spv.returncode},
        "probeCpp": str(PROBE_CPP.relative_to(ROOT)),
        "probeSo": str(PROBE_SO.relative_to(ROOT)),
        "cases": len(results),
        "allPass": all_pass,
        "results": results,
        "chain": chain,
        "anchors": {
            "positiveAllCasesPass": all_pass,
            "negativeBadGradDetected": bad_grad_detected,
            "badGrad": {"maxErr": bad_err, "limit": bad_lim},
            "negativeMutationDetected": mutation_detected,
            "mutation": mut_detail,
            "positiveChainAllPass": chain["allPass"] and chain["allNonzero"],
            "negativeChainForwardMutationDetected": chain_mutation_detected,
            "chainMutation": chain_mutation_detail,
            "negativeChainDroppedGradDetected": chain_dropped_detected,
            "chainDropped": {"allPass": chain_dropped["allPass"],
                             "failingParams": dropped_failing},
            "positiveKernelBiasChainNonzeroFinite": kbc_ok,
            "kernelBiasChain": {"finite": kbc_finite,
                                "velocityFactorGrad": g36[0],
                                "nonzeroGrads": kbc_nonzero_count,
                                "grads": g36},
            "positiveInstabilityAdjointChainMaskGrads": iac_ok,
            "instabilityAdjointChain": {"finite": iac_finite,
                                        "maskGrads": g37[3:7],
                                        "grads": g37},
        },
        "bugProbe": {
            "ok": bug_probe_ok,
            "rc": p_bug.returncode,
            "summary": bug_summary,
        },
    }
    REPORT.write_text(json.dumps(report, indent=2, ensure_ascii=False))
    ok = (all_pass and bad_grad_detected and mutation_detected
          and chain["allPass"] and chain["allNonzero"]
          and chain_mutation_detected and chain_dropped_detected and kbc_ok and iac_ok
          and bug_probe_ok)
    print(f"upscale_grad_check: {'PASS' if ok else 'FAIL'} "
          f"({len(results)} cases, {sum(1 for r in results if r['pass'])} pass; "
          f"chain {sum(1 for r in chain['params'] if r['ok'])}/"
          f"{len(chain['params'])}); "
          f"kernelBiasChain={'ok' if kbc_ok else 'FAIL'}; "
          f"instabilityAdjointChain={'ok' if iac_ok else 'FAIL'}; report = {REPORT}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
