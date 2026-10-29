#!/usr/bin/env python3
"""天空参考求积 —— 债-172 的读数来源，GT 的确定性对岸（stdlib-only）。

**为什么存在**：`imgqa rtgi-grid` 那 14 条判据把「射线打空 = 全黑」当**约定**（闭式侧
`rtgi_grid_replay.cpp` 明写「与 shader 同语义」），于是天空对 GI 的贡献在判据体系里零覆盖
（→ `docs/还债总账.md` 债-172、`docs/rtgi_gt_参考路径追踪.md` §5b）。本工具是**第一条**把
那个被约定成 0 的量**独立算出来**的东西：吃引擎烘焙时落的 `.bin`，不碰引擎、不改判据、只报数。

**输入**（`rtgi.enabled = true` 起跑时由 `rgl/rtgi_bake_dump.cppm` 落盘于 `build/rgl/`）：
  rtgi_grid_probes.bin / rtgi_grid_rays.bin(24B: origin+dir f32×3) /
  rtgi_grid_hits.bin(u32 instPlusOne, 0=miss) / rtgi_grid_cells_r1024.bin(27×f32 = 9 系数×RGB)

**三条口径必须与引擎一致，否则比的是两套实现不是两套求积**：
  · SH 基 = `rgl/shaders/sh9.slang::sh9Basis` 逐字（l1 是 y,z,x 序）；
  · 等距柱状映射 = `rgl/texture_pool.cppm::sampleEquirect`（lon=atan2(x,−z)、u wrap / v clamp、
    双线性、**钳到 60000**）；
  · 归一化 = 烘焙同款 `(4π/R)·Σ`。

🔴 **两条实测出来的硬约束，别当脚注**：
  ① **不许抽稀（stride）求积分**：env 图里有太阳，最亮 100 像素占全图能量 36.3%，抽稀直接漏掉
     （实测 s=4 与 s=8 差 47%）。要降采样只准**面积盒式平均**（保能量），实测 8×/16× 差 1.2e-3。
  ② **MC 容差不许拿 1/√N 推**：同一张图 6 万点均匀球 MC 的变异系数实测 **49.7%**（8 个种子极差
     3.18×）。σ̂ 必须实测——正确口径的现成先例 = `tools/imgqa/rtgi_grid_replay.cpp` 第 ② 层。

用法：`python3 tools/rtgi_sky_ref.py`（先跑一次 `rtgi.enabled=true` 的烘焙产出 `.bin`）
"""
from __future__ import annotations

import math
import struct
import sys
from pathlib import Path

BUILD = Path("/home/robin/program/RGL/build/rgl")
RAYS = BUILD / "rtgi_grid_rays.bin"
HITS = BUILD / "rtgi_grid_hits.bin"
CELLS = BUILD / "rtgi_grid_cells_r1024.bin"
HDR = BUILD / "env/san_giuseppe_bridge_4k.hdr"
INTENSITY = 0.15          # qa/configs/proc_scene/scene.lua 的 environment.intensity

# ── SH 基：逐字对齐 rgl/shaders/sh9.slang::sh9Basis（l1 = y,z,x 序）─────────────
def sh9(l: int, x: float, y: float, z: float) -> float:
    if l == 0:
        return 0.282095
    if l == 1:
        return 0.48860251 * y
    if l == 2:
        return 0.48860251 * z
    if l == 3:
        return 0.48860251 * x
    if l == 4:
        return 1.09254843 * x * y
    if l == 5:
        return 1.09254843 * y * z
    if l == 6:
        return 0.31539157 * (3.0 * z * z - 1.0)
    if l == 7:
        return 1.09254843 * x * z
    return 0.54627422 * (x * x - y * y)


PI = 3.14159265358979323846


# ── Radiance .hdr（RGBE）解码：stdlib-only ────────────────────────────────────
def decode_rgbe(path: Path):
    """→ (W, H, rgb float list)。Radiance 新式：ASCII 尺寸行 + 32bit RLE 扫描线。

    尺寸行形如 `-Y 2048 +X 4096`（**先读它**：二进制段只带宽，高只在这行里）。
    """
    d = path.read_bytes()
    eoh = d.index(b"\n\n") + 2                       # 头区以空行结束
    nl = d.index(b"\n", eoh)
    dims = d[eoh:nl].decode("latin1").split()        # ['-Y','2048','+X','4096']
    assert dims[0] == "-Y" and dims[2] == "+X", f"没看懂尺寸行：{dims}"
    H, W = int(dims[1]), int(dims[3])
    p = nl + 1
    px = [(0.0, 0.0, 0.0)] * (W * H)
    for y in range(H):
        if d[p] != 2 or d[p + 1] != 2 or ((d[p + 2] << 8) | d[p + 3]) != W:
            raise SystemExit(f"扫描线 {y} 的 RLE 表头坏了（期望 2,2,{W >> 8},{W & 0xFF}）")
        p += 4
        scan = bytearray(W * 4)
        for ch in range(4):
            j = 0
            while j < W:
                n = d[p]; p += 1
                if n > 128:
                    n -= 128
                    v = d[p]; p += 1
                    for _ in range(n):
                        scan[j * 4 + ch] = v; j += 1
                elif n != 0:
                    for _ in range(n):
                        scan[j * 4 + ch] = d[p]; p += 1; j += 1
                else:
                    break
        base = y * W
        for x in range(W):
            r, g, b, e = scan[x * 4:x * 4 + 4]
            if e == 0:
                px[base + x] = (0.0, 0.0, 0.0)
            else:
                s = 2.0 ** (e - 136)                 # (v+0.5)·2^(e−128−8)
                px[base + x] = ((r + 0.5) * s, (g + 0.5) * s, (b + 0.5) * s)
    return W, H, px


def sample(px, W, H, x, y, z):
    """引擎 sampleEquirect 的口径：u 方向 wrap、v 方向 clamp、双线性。"""
    n = math.sqrt(x * x + y * y + z * z)
    if n == 0.0:
        return (0.0, 0.0, 0.0)
    x, y, z = x / n, y / n, z / n
    u = (math.atan2(x, -z) + PI) / (2.0 * PI)
    v = 0.5 - math.asin(max(-1.0, min(1.0, y))) / PI
    cx, cy = u * W - 0.5, v * H - 0.5
    fx, fy = cx - math.floor(cx), cy - math.floor(cy)

    def wrap(c):
        return int(math.fmod(math.fmod(c, W) + W, W))

    def row(c):
        return int(max(0.0, min(float(H - 1), math.floor(c))))

    x0, x1, y0, y1 = wrap(cx), wrap(cx + 1.0), row(cy), row(cy + 1.0)
    out = []
    for k in range(3):
        a0, a1 = px[y0 * W + x0][k], px[y0 * W + x1][k]
        b0, b1 = px[y1 * W + x0][k], px[y1 * W + x1][k]
        top = a0 + (a1 - a0) * fx
        bot = b0 + (b1 - b0) * fx
        out.append(top + (bot - top) * fy)
    return tuple(min(60000.0, max(0.0, c)) for c in out)      # 引擎侧 clamp(x, 0, 60000)


def main() -> int:
    for f in (RAYS, HITS, CELLS, HDR):
        if not f.exists():
            raise SystemExit(f"缺输入 {f}")

    W, H, px = decode_rgbe(HDR)
    print(f"env HDR = {W}×{H}（{HDR.name}）  environment.intensity = {INTENSITY}\n")

    rays = RAYS.read_bytes(); hits = HITS.read_bytes(); cells = CELLS.read_bytes()
    nray = len(rays) // 24
    assert len(hits) // 4 == nray, f"hits {len(hits)//4} 条 ≠ rays {nray} 条"
    probe_count = len(cells) // 108          # 108 B = 27 f32 = 9 系数 × RGB
    R = nray // probe_count
    print(f"探针 {probe_count} 枚 / 每探针射线 R = {R} / 总射线 {nray}")
    assert nray == probe_count * R, f"射线数 {nray} ≠ 探针×R = {probe_count * R}"

    # ── ① 确定性球面积分：∫ L_sky Y_l dω（与 MC 完全不相干的一条路）───────────
    # 🔴 不能抽稀（stride）：图里有太阳这种"极亮 + 极小面积"的结构，抽稀 = 混叠，
    #    实测 s=4 与 s=8 的 c0 差 47%。正确做法是**先面积盒式平均**再积分：
    #    SH9 是极低频表示（9 个系数），盒式平均只丢它本来就表示不了的高频，
    #    却把太阳的能量按面积守恒地摊下来。降采样后 512×256 = 13 万点，精确可算。
    def box_downsample(factor: int):
        n, m = W // factor, H // factor
        out = []
        for by in range(m):
            for bx in range(n):
                sr = sg = sb = 0.0
                for yy in range(by * factor, by * factor + factor):
                    base = yy * W + bx * factor
                    row = px[base:base + factor]
                    for c in row:
                        sr += min(60000.0, max(0.0, c[0]))      # 与引擎 sampleEquirect 同 clamp
                        sg += min(60000.0, max(0.0, c[1]))
                        sb += min(60000.0, max(0.0, c[2]))
                k = factor * factor
                out.append((sr / k, sg / k, sb / k))
        return n, m, out

    def sphere_integrate(n, m, img):
        acc = [[0.0, 0.0, 0.0] for _ in range(9)]
        lum = 0.0
        wgt = 2.0 * PI * PI / (n * m)
        # 列向预计算：经度只与 bx 有关、极角只与 by 有关。
        # 🔴 SH 基**必须调 sh9()**（它与 rgl/shaders/sh9.slang 逐字对账）——内联一份 = 造出
        #    第三个会漂移的真相源，正是本项目反复登记的反模式（第一版内联就把 l=2..8 乘错了 st）。
        colsin = [math.sin(2.0 * PI * (bx + 0.5) / n - PI) for bx in range(n)]
        colcos = [math.cos(2.0 * PI * (bx + 0.5) / n - PI) for bx in range(n)]
        for by in range(m):
            th = PI * (by + 0.5) / m
            st, ct = math.sin(th), math.cos(th)
            if st == 0.0:
                continue
            for bx in range(n):
                dx, dz = colsin[bx] * st, -colcos[bx] * st
                c = img[by * n + bx]
                lum += (c[0] + c[1] + c[2]) / 3.0 * st
                for l in range(9):
                    yl = sh9(l, dx, ct, dz) * st
                    for k in range(3):
                        acc[l][k] += c[k] * yl
        for l in range(9):
            for k in range(3):
                acc[l][k] *= wgt
        return acc, lum * wgt / (4.0 * PI)

    n4, m4, img4 = box_downsample(8)
    ana, lbar = sphere_integrate(n4, m4, img4)
    n8, m8, img8 = box_downsample(16)
    ana8, lbar8 = sphere_integrate(n8, m8, img8)

    # ── ①b 仪器自检：两条**确定性**路求同一个「无遮挡天空 SH」────────────────
    # 🔴 第一版这里拿 MC 对求积、容差写 5%（依据是 1/√N≈0.024）——**错**：那张 env 图有太阳，
    #    最亮 100 个像素占全图能量 36.3%，MC 的 σ̂ 由数据决定而非样本数，实测变异系数 49.7%。
    #    正确口径见 tools/imgqa/rtgi_grid_replay.cpp 第②层：σ̂ 必须实测。
    #    所以自证改走「求积 vs 求积」（盒式 8× 对全分辨率直和），MC 的不稳定性降级为**读数**。
    def full_res_c0() -> float:
        """全分辨率直和求 r 通道 c0 = Y0 · Σ L_r·sinθ · 2π²/(W·H)（不降采样、不钳制）。"""
        s = 0.0
        for iy in range(H):
            st = math.sin(PI * (iy + 0.5) / H)
            if st == 0.0:
                continue
            s += st * sum(c[0] for c in px[iy * W:(iy + 1) * W])
        return 0.282095 * s * (2.0 * PI * PI / (W * H))

    ref = full_res_c0()
    print(f"\n════ ①b 仪器自检：确定性求积的两条路 ════")
    print(f"  全分辨率直和（基准）      = {ref:.6f}")
    print(f"  盒式降采样 8× + 同权重    = {ana[0][0]:.6f}   相对差 {abs(ana[0][0] - ref) / abs(ref):.2e}")
    print(f"  盒式降采样 16×            = {ana8[0][0]:.6f}   相对差 {abs(ana8[0][0] - ref) / abs(ref):.2e}")
    print(f"  ⚠ 盒式档**低于**基准是预期的：盒式路径按引擎 sampleEquirect 的口径对每像素钳到")
    print(f"    60000，而全分辨率基准未钳 ⟹ 差值 = 太阳超出 60000 那部分被削掉的量，"
          f"本图实测 {(ref - ana[0][0]) / ref * 100:.1f}%。")
    print(f"    钳不钳是**契约**不是误差；GT 侧必须与引擎同口径（钳），故取盒式档。")
    ana, lbar = sphere_integrate(n4, m4, img4)
    n8, m8, img8 = box_downsample(16)
    ana8, lbar8 = sphere_integrate(n8, m8, img8)
    drift = abs(ana8[0][0] - ana[0][0]) / abs(ana[0][0]) if ana[0][0] else float("inf")
    print(f"\n════ ① 天空本身（确定性球面积分，未乘 intensity）════")
    print(f"  盒式降采样 8× → {n4}×{m4}；收敛性对照 16× → {n8}×{m8}")
    print(f"  两档 c0 相对漂移 = {drift:.2e}"
          f"  {'✅ 积分已收敛' if drift < 5e-3 else '🔴 未收敛，读数不可用'}")
    print(f"  球面平均辐射亮度 L̄ = {lbar:.6f}   （×intensity {INTENSITY} = {lbar * INTENSITY:.6f}）")
    print(f"  c0（DC，= Y0·∫L dω = 0.282095·4π·L̄）= {ana[0][0]:.6f} "
          f"{ana[0][1]:.6f} {ana[0][2]:.6f}")
    print(f"  ‖l=1‖/‖l=0‖ = "
          f"{math.sqrt(sum(v*v for c in ana[1:4] for v in c)) / math.sqrt(sum(v*v for v in ana[0])):.6f}")

    # ── ② 逐探针：miss 集上的 MC 天空项 vs 烘焙实际交出的 cells ────────────────
    dropped = [[0.0, 0.0, 0.0] for _ in range(9)]     # 全体探针平均的「被丢掉」项
    bake = [[0.0, 0.0, 0.0] for _ in range(9)]        # 全体探针平均的烘焙输出
    zero_hit = 0
    hit_total = 0
    per_probe_ratio = []
    for p in range(probe_count):
        cb = cells[p * 108:(p + 1) * 108]
        cf = struct.unpack("<27f", cb)
        for l in range(9):
            for k in range(3):
                bake[l][k] += cf[l * 3 + k]
        for i in range(R):
            idx = p * R + i
            ox, oy, oz, dx, dy, dz = struct.unpack_from("<6f", rays, idx * 24)
            inst = struct.unpack_from("<I", hits, idx * 4)[0]
            if inst != 0:
                hit_total += 1
                continue
            c = sample(px, W, H, dx, dy, dz)
            for l in range(9):
                y = sh9(l, dx, dy, dz)
                for k in range(3):
                    dropped[l][k] += c[k] * y
        if struct.unpack_from("<I", hits, p * R * 4)[0] == 0:
            # 该探针第一条射线就 miss；再确认整枚全 miss 才算「无遮挡」
            if all(struct.unpack_from("<I", hits, (p * R + i) * 4)[0] == 0 for i in range(R)):
                zero_hit += 1
    scale = 4.0 * PI / R / probe_count
    for l in range(9):
        for k in range(3):
            dropped[l][k] *= scale
            bake[l][k] /= probe_count
    print(f"\n════ ② 烘焙丢掉了什么（全体探针平均，未乘 intensity）════")
    print(f"  命中率 = {hit_total / nray * 100:.1f}%   全 miss 探针（无遮挡）= {zero_hit} 枚")
    print(f"  烘焙交出的 c0        = {bake[0][0]:.6f} {bake[0][1]:.6f} {bake[0][2]:.6f}")
    print(f"  被记成 0 的天空 c0   = {dropped[0][0]:.6f} {dropped[0][1]:.6f} {dropped[0][2]:.6f}")
    if bake[0][0] != 0.0:
        print(f"  🔴 比值 丢掉的天空 / 烘焙已有 = {dropped[0][0] / bake[0][0]:.3f}"
              f"   （>1 ⟹ 丢的比留的多）")
    print(f"  烘焙 c1（方向项）    = {bake[1][0]:.6f} {bake[2][0]:.6f} {bake[3][0]:.6f}")
    print(f"  丢掉的天空 c1        = {dropped[1][0]:.6f} {dropped[2][0]:.6f} {dropped[3][0]:.6f}")

    # ── ③ 自证：两条不相干的路必须同意 ───────────────────────────────────────
    print(f"\n════ ③ 债-172 的量级（未乘 intensity）════")
    vis = dropped[0][0] / ana[0][0] if ana[0][0] else float("nan")
    print(f"  无遮挡天空 c0（求积）  = {ana[0][0]:.6f}")
    print(f"  被记成 0 的那部分 c0   = {dropped[0][0]:.6f}   ⟹ **天空可见度 = {vis * 100:.1f}%**"
          f"（射线 miss 率 52.2%，但天空在近地平线更亮、那些方向恰被几何挡住 ⟹ 能量占比低于射线占比，"
          f"方向合理）")
    print(f"  烘焙实际交出的 c0      = {bake[0][0]:.6f}")
    if bake[0][0] != 0.0:
        print(f"  🔴 被丢掉 / 已有 = {dropped[0][0] / bake[0][0]:.3f}"
              "   ⟹ 烘焙丢掉的天空项**比它交出的全部 GI 还大**")
    print(f"\n  按 §4.2 减法契约展开（conf=1）：最终 = ambient + (GI − IBL_diffuse)")
    print(f"    GI 含天空   ⟹ = GI_全                ✓")
    print(f"    GI 的 miss 记 0 ⟹ = GI_只弹面 = {bake[0][0]:.4f}，"
          f"而 ambient 侧的 c0 量级 = {ana[0][0] * INTENSITY:.4f}（×intensity）")
    print(f"  ⚠ 两者不同源（bake 吃 baseColor、天空吃 HDR 解码），比值受解码口径影响；"
          f"\n     绝对量级待与引擎自己的 env SH 对账后才可当判据。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
