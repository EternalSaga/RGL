#!/usr/bin/env python3
"""把 GT 的天空/IBL 读数画成探针网格 PNG（诊断图，只报不判）。

产物（默认写 build/rgl/screenshots/）：
  · gt_ibl_ao.png        逐探针 AO = E_sky_occluded / E_sky_global（辐照度域，10 法向最小二乘）
  · gt_ibl_raw.png       全局天空 SH 相对 GT 含遮挡天空的相对误差（逐探针）
  · gt_ibl_residual.png  套上最优全局三带增益后的残差（空间残差）
  · gt_sky_fraction.png  天空份额 = |E_total − E_surface| / E_total（逐探针）

输入（引擎 `rtgi.reference = true` 的落盘产物，布局 = RtgiProbeGridCell = 27×f32）：
  rt_gt_sky_cells.bin / rt_gt_sky_cells_unocc.bin / rt_gt_sky_analytic.bin / rt_gt_cells.bin
  rt_gt_bounce_cells.bin

口径与 docs/rtgi_gt_参考路径追踪.md §3.1/§6f 一致：
  · 辐照度域 10 法向（6 轴 + 4 四面体），余弦卷积 E = π·c0·Y0 + (2π/3)·Σl1 + (π/4)·Σl2；
  · 最优三带增益 = 最小二乘（跨探针×法向×通道，单一组 l0/l1/l2）；
  · 颜色映射是**诊断用**的线性分段色带（蓝→青→绿→黄→红），不是判据。

用法：`python3 tools/gt_ibl_maps.py [--bin-dir DIR] [--out-dir DIR]`
只用 stdlib（zlib 手写 PNG），不依赖 numpy/Pillow。
"""

import argparse
import math
import os
import struct
import sys
import zlib

# 探针网格分辨率（与 configs/runtime.lua 的 rtgi.grid.res 同源；脚本只画图，不做对账）。
RES_X, RES_Y, RES_Z = 8, 4, 8

# SH9 基函数（与 scene.slang::irradianceSH 同序：l1 = y,z,x）
_K0, _K1, _K2A, _K2B, _K2C = 0.282095, 0.48860251, 1.09254843, 0.31539157, 0.54627422


def sh_basis(l, n):
    x, y, z = n
    return [_K0, _K1 * y, _K1 * z, _K1 * x, _K2A * x * y, _K2A * y * z,
            _K2B * (3.0 * z * z - 1.0), _K2A * x * z, _K2C * (x * x - y * y)][l]


def band_of(l):
    return 0 if l == 0 else (1 if l <= 3 else 2)


def band_factor(b):
    return math.pi if b == 0 else (2.0 * math.pi / 3.0 if b == 1 else math.pi / 4.0)


def irradiance(cell, n):
    e = [0.0, 0.0, 0.0]
    for l in range(9):
        y = sh_basis(l, n)
        k = band_factor(band_of(l))
        for ch in range(3):
            e[ch] += k * cell[l * 3 + ch] * y
    return e


def irradiance_bands(cell, n):
    out = [[0.0] * 3 for _ in range(3)]
    for l in range(9):
        y = sh_basis(l, n)
        b = band_of(l)
        k = band_factor(b)
        for ch in range(3):
            out[b][ch] += k * cell[l * 3 + ch] * y
    return out


def normals():
    ns = [[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]]
    s = 1.0 / math.sqrt(3.0)
    ns += [[s, s, s], [s, -s, -s], [-s, s, -s], [-s, -s, s]]
    return ns


def read_cells(path):
    raw = open(path, "rb").read()
    n = len(raw) // (27 * 4)
    return [struct.unpack("<27f", raw[i * 108:(i + 1) * 108]) for i in range(n)]


def fit_band_gain(band_samples, targets):
    """最小二乘 3×3（Cramer）；退化时返回全 1。"""
    a = [[0.0] * 3 for _ in range(3)]
    b = [0.0] * 3
    for bs, t in zip(band_samples, targets):
        for r in range(3):
            b[r] += bs[r] * t
            for c in range(3):
                a[r][c] += bs[r] * bs[c]

    def det3(m):
        return (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
                - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))

    d = det3(a)
    if abs(d) < 1e-12:
        return [1.0, 1.0, 1.0]
    gain = []
    for col in range(3):
        m = [[(b[r] if c == col else a[r][c]) for c in range(3)] for r in range(3)]
        gain.append(det3(m) / d)
    return gain


def color(t):
    t = max(0.0, min(1.0, t))
    stops = [(0.0, (20, 30, 120)), (0.25, (0, 180, 220)), (0.5, (0, 200, 80)),
             (0.75, (240, 220, 0)), (1.0, (220, 40, 20))]
    for i in range(len(stops) - 1):
        a, ca = stops[i]
        b, cb = stops[i + 1]
        if a <= t <= b:
            u = (t - a) / (b - a) if b > a else 0.0
            return tuple(int(ca[k] + (cb[k] - ca[k]) * u) for k in range(3))
    return stops[-1][1]


def write_png(path, values):
    """2×2 面板：每格 = 一个 y 层的 8×8 (x,z) 网格；值域按 min..max 归一化。"""
    lo, hi = min(values), max(values)
    span = max(1e-9, hi - lo)
    block, gap = 32, 4
    width = 2 * (RES_X * block) + gap
    height = 2 * (RES_Z * block) + gap
    img = bytearray([16, 16, 16] * (width * height))
    for iy in range(RES_Y):
        ox = (iy % 2) * (RES_X * block + gap)
        oy = (iy // 2) * (RES_Z * block + gap)
        for iz in range(RES_Z):
            for ix in range(RES_X):
                k = (iz * RES_Y + iy) * RES_X + ix
                c = color((values[k] - lo) / span)
                for yy in range(block):
                    for xx in range(block):
                        o = (((oy + iz * block + yy) * width) + ox + ix * block + xx) * 3
                        img[o:o + 3] = bytes(c)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    raw = b"".join(b"\x00" + bytes(img[y * width * 3:(y + 1) * width * 3])
                   for y in range(height))
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    open(path, "wb").write(png)
    return lo, hi


def safe_div(a, b):
    return a / b if abs(b) > 1e-12 else 0.0


def main():
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bin-dir", default=os.path.join(here, "build", "rgl"))
    ap.add_argument("--out-dir", default=os.path.join(here, "build", "rgl", "screenshots"))
    args = ap.parse_args()
    need = ["rt_gt_sky_cells.bin", "rt_gt_sky_cells_unocc.bin", "rt_gt_sky_analytic.bin",
            "rt_gt_cells.bin", "rt_gt_bounce_cells.bin"]
    for name in need:
        if not os.path.exists(os.path.join(args.bin_dir, name)):
            sys.exit(f"缺少输入 {name}：先跑 `just smoke --config-base qa/configs/proc_scene "
                     f"--set rtgi.enabled=true --set rtgi.reference=true`")
    sky = read_cells(os.path.join(args.bin_dir, "rt_gt_sky_cells.bin"))
    unocc = read_cells(os.path.join(args.bin_dir, "rt_gt_sky_cells_unocc.bin"))
    total = read_cells(os.path.join(args.bin_dir, "rt_gt_cells.bin"))
    surf = read_cells(os.path.join(args.bin_dir, "rt_gt_bounce_cells.bin"))
    analytic = struct.unpack("<27f", open(os.path.join(args.bin_dir,
                                                       "rt_gt_sky_analytic.bin"), "rb").read())
    ns = normals()
    probes = min(len(sky), len(total), len(surf), len(unocc), RES_X * RES_Y * RES_Z)

    # AO：逐探针、跨 10 法向×通道的最小二乘（E_occ / E_unocc 的整体比值）
    ao = []
    for p in range(probes):
        num = den = 0.0
        for n in ns:
            eo = irradiance(sky[p], n)
            eu = irradiance(unocc[p], n)
            for ch in range(3):
                num += eo[ch] * eu[ch]
                den += eu[ch] * eu[ch]
        ao.append(max(0.0, min(1.0, safe_div(num, den))))

    # IBL：全局天空 SH（analytic）vs GT 含遮挡天空；raw 与最优三带增益后
    bands, targets = [], []
    for p in range(probes):
        for n in ns:
            e = irradiance(sky[p], n)
            b = irradiance_bands(analytic, n)
            for ch in range(3):
                bands.append([b[0][ch], b[1][ch], b[2][ch]])
                targets.append(e[ch])
    gain = fit_band_gain(bands, targets)
    target_sq = sum(t * t for t in targets)
    target_rms = max(math.sqrt(target_sq / max(1, len(targets))), 1e-6)
    raw_err, best_err = [], []
    idx = 0
    for p in range(probes):
        sq_r = sq_b = 0.0
        for n in ns:
            e = irradiance(sky[p], n)
            b = irradiance_bands(analytic, n)
            for ch in range(3):
                pred = b[0][ch] + b[1][ch] + b[2][ch]
                sq_r += (pred - e[ch]) ** 2
                pred_b = gain[0] * b[0][ch] + gain[1] * b[1][ch] + gain[2] * b[2][ch]
                sq_b += (pred_b - e[ch]) ** 2
                idx += 1
        raw_err.append(math.sqrt(sq_r / (len(ns) * 3)) / target_rms)
        best_err.append(math.sqrt(sq_b / (len(ns) * 3)) / target_rms)

    # 天空份额：|E_total − E_surface| / E_total（逐探针，法向×通道 RMS）
    sky_frac = []
    for p in range(probes):
        sq = tot = 0.0
        for n in ns:
            et = irradiance(total[p], n)
            es = irradiance(surf[p], n)
            for ch in range(3):
                sq += (et[ch] - es[ch]) ** 2
                tot += et[ch] ** 2
        sky_frac.append(math.sqrt(safe_div(sq, tot)))

    os.makedirs(args.out_dir, exist_ok=True)
    for name, vals in (("gt_ibl_ao.png", ao), ("gt_ibl_raw.png", raw_err),
                       ("gt_ibl_residual.png", best_err),
                       ("gt_sky_fraction.png", sky_frac)):
        lo, hi = write_png(os.path.join(args.out_dir, name), vals)
        print(f"{name}: {len(vals)} 探针，值域 [{lo:.4f}, {hi:.4f}]")
    print(f"最优三带增益 = ({gain[0]:.4f}, {gain[1]:.4f}, {gain[2]:.4f})")
    print(f"AO 均值 = {sum(ao) / max(1, len(ao)):.4f}")


if __name__ == "__main__":
    main()
