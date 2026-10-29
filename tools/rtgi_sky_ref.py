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
    双线性；**上界不钳**，理由见下面第 ③ 条）；
  · 归一化 = 烘焙同款 `(4π/R)·Σ`。

🔴 **三条实测出来的硬约束，别当脚注**：
  ① **不许抽稀（stride）求积分**：env 图里有太阳，最亮 100 像素占全图能量 36.3%，抽稀直接漏掉
     （实测 s=4 与 s=8 差 47%）。要降采样只准**面积盒式平均**（保能量），实测 8×/16× 差 1.2e-3。
  ② **MC 容差不许拿 1/√N 推**：同一张图 6 万点均匀球 MC 的变异系数实测 **49.7%**（8 个种子极差
     3.18×）。σ̂ 必须实测——正确口径的现成先例 = `tools/imgqa/rtgi_grid_replay.cpp` 第 ② 层。
  ③ 🔴 **上界不钳 60000**（第一版钳了，且注释**错指 `sampleEquirect`**）。实测依据：
     `rgl/texture_pool.cppm` 里那个 `glm::clamp(..., 0, 60000)` 位于 **`loadEnvCubeMapHdr`
     的 `packHalf2x16` 之前**，注释自述理由是「超亮 texel packHalf2x16 溢出成 inf」
     —— half 上限 65504，**是存储格式约束，不是辐射度量约定**。而 `sampleEquirect` 本体
     **没有任何上界钳制**（只有 asin 的 `clamp(dir.y,−1,1)` 与 v 索引钳），
     `projectRadianceSH9(*src)` 吃的是**未钳的解码图** ⟹ 环境的**漫反射 SH 路不钳**，
     只有**镜面立方图路钳**。本表将来存 float32 `StructuredBuffer`，不存在 half 溢出。
     ⚠ 且**必须**与 `projectRadianceSH9` 同口径：债-172 的减法契约要 GI 的天空项与
     `IBL_diffuse` 相消，一边钳一边不钳会留下**约 5% 的假「遮挡改正」残差**。
     实测本图：单通道最大 98,560，超 60000 的纹素只有 **22 个（0.00026% 面积）**，
     但钳掉的是**面积加权总能量的 5.157%**（三通道和）；**r 通道是 9.5%**
     （c0 实测 2.803 → 3.098，太阳偏红，逐通道差很多）。尖峰特征就是这种东西：
     **面积占比与能量占比差四个数量级，而逐通道的比例还各不相同**。

用法：`python3 tools/rtgi_sky_ref.py`（先跑一次 `rtgi.enabled=true` 的烘焙产出 `.bin`）
"""
from __future__ import annotations

import bisect
import math
import random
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


def eval_sh9(c, x: float, y: float, z: float):
    """SH9 综合：L(d) = Σ_l c[l]·Y_l(d)。基与 `sh9` 同一个，不另写一份。

    这是**方案 C** 的核心：烘焙的 miss 分支不查表，而是把环境光自己的 SH9 展开成
    方向函数再取值。§4.2 原文说的「必须回落到 SH」字面就是这个，且引擎侧
    `env_sh::projectRadianceSH9` 的产物已经在显存里（`env.setIrradianceSH`）。
    """
    out = [0.0, 0.0, 0.0]
    for l in range(9):
        b = sh9(l, x, y, z)
        for k in range(3):
            out[k] += c[l][k] * b
    return out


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
    return tuple(max(0.0, c) for c in out)   # 只钳下界；不钳 60000，理由见文件头第 ③ 条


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
    _bd_cache = {}                                # ①e/①f/①g 三处都要同一批降采样，别重算

    def box_downsample(factor: int):
        if factor in _bd_cache:
            return _bd_cache[factor]
        n, m = W // factor, H // factor
        out = []
        for by in range(m):
            for bx in range(n):
                sr = sg = sb = 0.0
                for yy in range(by * factor, by * factor + factor):
                    base = yy * W + bx * factor
                    row = px[base:base + factor]
                    for c in row:
                        sr += max(0.0, c[0])   # 上界不钳：那个 60000 属于 packHalf2x16
                        sg += max(0.0, c[1])   #   的 half 溢出保护，不在本条路径上
                        sb += max(0.0, c[2])   #   （文件头第 ③ 条）
                k = factor * factor
                out.append((sr / k, sg / k, sb / k))
        _bd_cache[factor] = (n, m, out)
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
    print(f"  🔴 盒式档与全分辨率基准现在应当**吻合到收敛精度**（第一版差 ~5%，因为盒式路径")
    print(f"    钳到 60000 而基准不钳）。那个钳制属于 `packHalf2x16` 的 half 溢出保护，")
    print(f"    **不在本条路径上**（文件头第 ③ 条）；实测差值 = {abs(ana[0][0] - ref) / abs(ref) * 100:.3f}%。")
    print(f"    ⚠ 若这一差值重新变成百分之几 = 有人把上界钳制加回来了，而它会**静默**把")
    print(f"      天空能量削掉约 5%，并与 `projectRadianceSH9`（不钳）口径分叉。")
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

    # ── ①c 债-173 的解法：按亮度 × sinθ 建 CDF 做重要性采样 ──────────────────
    # 为什么不是"先找太阳"：那要在资产上定阈值，换一张 env 就失效，而且阈值本身没人守。
    # 按亮度分层采样不需要知道亮区在哪、对 bistro 的 env 一样成立，且本来就是 PT 前端的部件。
    #
    # 目标离散和（与 ① 的求积**同一个**目标，不是连续近似）：
    #   Q_l = 2π²/(W·H) · Σ_i L_i·sinθ_i·Y_l(d_i)
    # 采样 π_i ∝ a_i = L_i·sinθ_i（cell 粒度），无偏估计
    #   Q̂_l = 2π² · mean_k[ a_{i_k}·Y_l(d_{i_k}) / ((W·H)·π_{i_k}) ]
    # 逐像素概率 π_i = A_cell/(A_tot·cell²) ⟹ 除数 = A_tot·cell²/(W·H)，**与 cell 无关**，
    # 于是每个样本的权重就是 (W·H)/A_tot × Y_l —— 这正是 pdf ∝ 被积函数时"零方差"的形态，
    # 残余方差只来自 cell 内部 L 的不均匀。
    def build_env_cdf(cell: int):
        ncx, ncy = W // cell, H // cell
        assert ncx * cell == W and ncy * cell == H, f"cell={cell} 不整除 {W}×{H}"
        w = [0.0] * (ncx * ncy)
        colcell = [ix // cell for ix in range(W)]
        for iy in range(H):
            st = math.sin(PI * (iy + 0.5) / H)
            if st <= 0.0:
                continue
            rowbase = (iy // cell) * ncx
            base = iy * W
            for ix in range(W):
                c = px[base + ix]
                # 历史：这里曾**逐通道**钳到 60000 再取均值——pdf 与权重必须同口径，
                #    先均值后钳会把单通道爆亮的像素算成 60000 而非 ~20066 ⟹ pdf 不再 ∝
                #    被积函数，l=0 的零方差性质被破坏（实测偏 2.6%，被 ①c 解析锚点抓到，
                #    主对照 z<2 完全看不出来）。上界钳制现已整个去掉（文件头第 ③ 条），
                #    该风险随之消失，但**教训照旧成立**：pdf 与积分必须吃同一个函数，
                #    两边口径差一点 = 不随样本数收敛的偏差。
                lum = (max(0.0, c[0]) + max(0.0, c[1]) + max(0.0, c[2])) / 3.0
                if lum > 0.0:
                    w[rowbase + colcell[ix]] += lum * st
        tot = sum(w)
        assert tot > 0.0, "全图亮度为零，CDF 无从建立"
        cdf, acc = [], 0.0
        for v in w:
            acc += v
            cdf.append(acc / tot)
        cdf[-1] = 1.0
        return ncx, ncy, w, cdf, tot

    def is_sample_sh9(cell: int, n: int, seed: int):
        """→ (9 个系数 × r 通道的估计值, 每个系数的样本 σ)。"""
        ncx, ncy, w, cdf, tot = build_env_cdf(cell)
        rnd = random.Random(seed)
        c2 = cell * cell
        # π_i = A_cell/(A_tot·c2)，pdf 由**亮度**建，但被积函数按**通道**分开累积
        # （🔴 第一版拿亮度积分去比 r 通道基准 ⟹ l=0 出现 z=9.5 的"系统性偏差"，
        #    那是单位错，不是采样问题。亮度积分 = 三通道积分的算术平均，由线性性恒等。）
        # 样本项_k = L_k·st·A_tot·c2/(A_cell·W·H)·Y_l
        denom = W * H
        smp = [[0.0] * n for _ in range(27)]        # 索引 = l*3 + 通道（9 系数 × RGB）
        smp_lum0 = [0.0] * n                          # 亮度的 l=0 序列（锚点专用，σ̂ 要实测）
        for k in range(n):
            j = bisect.bisect_right(cdf, rnd.random())
            if j >= len(cdf):
                j = len(cdf) - 1
            acell = w[j]
            if acell <= 0.0:
                continue                             # 该 cell 权重 0 ⟹ 概率 0，采不到；兜底
            cy, cx = divmod(j, ncx)
            ix = cx * cell + int(rnd.random() * cell)
            iy = cy * cell + int(rnd.random() * cell)
            th = PI * (iy + 0.5) / H
            st, ct = math.sin(th), math.cos(th)
            lon = 2.0 * PI * (ix + 0.5) / W - PI
            dx, dz = math.sin(lon) * st, -math.cos(lon) * st
            c = px[iy * W + ix]
            clamped = (max(0.0, c[0]), max(0.0, c[1]), max(0.0, c[2]))  # 仅下界
            common = st * tot * c2 / (acell * denom)
            lum = (clamped[0] + clamped[1] + clamped[2]) / 3.0
            smp_lum0[k] = lum * common * 0.282095      # Y0 是常数
            for l in range(9):
                y = sh9(l, dx, ct, dz) * common
                base = l * 3
                for ch in range(3):
                    smp[base + ch][k] = clamped[ch] * y
        est, sig = [], []
        for i in range(27):
            m = sum(smp[i]) / n
            v = sum((x - m) ** 2 for x in smp[i]) / (n - 1) if n > 1 else 0.0
            est.append(2.0 * PI * PI * m)
            sig.append(2.0 * PI * PI * math.sqrt(v / n))           # 均值的标准误
        # l=0 精确对照：亮度积分 = 三通道积分的算术平均（线性性，恒等），
        # 而 pdf ∝ 亮度·sinθ 时 l=0 的期望可解析写成 2π²·Y0·A_tot/(W·H)。
        # 🔴 锚点的容差必须是 **z 分数 + 实测 σ̂**，不是绝对相对差：IS 估计量自身带统计误差
        #    （本图 N=4 万时 CV ≈ 0.8%），拿 5e-3 的绝对阈值去卡它，会把"正常噪声"判成
        #    "加权有错"——2026-10-29 实测踩过（差 7.8e-3 而 σ̂ = 2.2e-2，z 只有 0.9）。
        #    σ̂ 直接由亮度序列实测，不拿三通道 σ̂ 平均近似（三通道强相关，近似会偏）。
        ml = sum(smp_lum0) / n
        vl = sum((x - ml) ** 2 for x in smp_lum0) / (n - 1) if n > 1 else 0.0
        lum0 = 2.0 * PI * PI * ml
        sig_lum0 = 2.0 * PI * PI * math.sqrt(vl / n)
        analytic = 2.0 * PI * PI * 0.282095 * tot / denom
        return est, sig, lum0, analytic, sig_lum0

    N_IS = 40000
    est, sig, lum0, analytic, sig_lum0 = is_sample_sh9(16, N_IS, seed=20261029)
    print(f"\n════ ①c 重要性采样（cell 16×16，N={N_IS}，pdf ∝ 亮度·sinθ）════")
    z_anchor = abs(lum0 - analytic) / sig_lum0 if sig_lum0 > 0 else float("inf")
    rel0 = abs(lum0 - analytic) / abs(analytic) if analytic else float("inf")
    print(f"  🔴 **阳性锚点**（pdf ∝ 被积函数时 l=0 的期望可解析求出，不依赖任何采样）：")
    print(f"     解析值 2π²·Y0·A_tot/(W·H) = {analytic:.6f}")
    print(f"     IS 实测（亮度序列）        = {lum0:.6f}   相对差 {rel0:.2e}")
    print(f"     σ̂(实测，亮度序列)          = {sig_lum0:.2e}   ⟹ **z = {z_anchor:.2f}**"
          f"  {'✅ IS 机器本身是对的' if z_anchor < 5 else '🔴 IS 加权/归一化有错，下面全部读数作废'}")
    print("     ⚠ 锚点判据是 z 分数，不是绝对相对差——IS 估计量自带统计误差，"
          "拿绝对阈值卡它会把噪声判成错。")
    print("     ⚠ **探测下限 ≈ 4.6% 偏差**（N=4 万，变异实测：1%→z 0.28、4%→z 4.08、5%→z 5.31）。"
          "\n       小于它的系统性偏差这条锚点抓不到——要更灵敏只能加 N（σ̂ ∝ 1/√N）。")
    print(f"\n  {'阶':<5} {'求积(基准)':>12} {'IS 估计':>12} {'σ̂(实测)':>11} {'z':>7} {'相对差':>9}")
    zmax = 0.0
    for l in range(9):
        q, e, s = ana[l][0], est[l * 3], sig[l * 3]        # 与基准同取 r 通道
        z = abs(e - q) / s if s > 0 else float("inf")
        zmax = max(zmax, z)
        rel = abs(e - q) / abs(q) if q else float("inf")
        print(f"  l={l:<3} {q:>12.5f} {e:>12.5f} {s:>11.2e} {z:>7.2f} {rel:>9.4f}")
    print(f"\n  🔴 容差按**实测 σ̂** 定，不按 1/√N 猜（债-173 的教训）。判据形态 = z 分数：")
    print(f"     最大 z = {zmax:.2f}  ⟹  {'✅ 两条独立求积在噪声内一致' if zmax < 5 else '🔴 仍有结构性分歧'}")
    print("     ⚠ 基准是**盒式降采样 8×** 的求积，IS 吃的是全分辨率像素 ⟹ 两者差里含一份")
    print("        离散化差（非噪声，z 压不掉）。它的上界由 ① 的收敛性读数给定：8× 与 16× 差 1.2e-3。")
    print(f"     （z 阈值取 5，与 `rtgi_grid_replay.cpp` 第②层同口径：9 系数 × 3 通道 = 27 格，"
          f"单侧 5σ 期望越界 ≈ 8e-6 格）")

    # ── ①d 外推到烘焙规模：债-173 的决策数 ──────────────────────────────────
    # σ ∝ 1/√N。烘焙出厂 rays_per_probe = 1024，问的是"在那儿天空项的噪声是多少"。
    R_BAKE = 1024
    s0, e0 = sig[0], est[0]
    cv_is = s0 / abs(e0) if e0 else float("inf")
    cv_is_1024 = cv_is * math.sqrt(N_IS / R_BAKE)
    cv_uni_60k = 0.497                                    # ① 里实测的均匀球变异系数（N=60000）
    cv_uni_1024 = cv_uni_60k * math.sqrt(60000.0 / R_BAKE)
    print(f"\n════ ①d 外推到烘焙规模（rays_per_probe = {R_BAKE}，σ ∝ 1/√N）════")
    print(f"  按亮度 IS：N={N_IS} 时 CV = {cv_is * 100:.2f}%  ⟹  1024 射线时 **{cv_is_1024 * 100:.1f}%**")
    print(f"  均匀球  ：N=60000 时 CV = 49.7%（实测） ⟹  1024 射线时 **{cv_uni_1024 * 100:.0f}%**")
    print(f"  ⟹ 债-172 的修法**存在**：IS 之后 1024 条射线就能把天空项做到 "
          f"{cv_is_1024 * 100:.0f}% 噪声；均匀采样则彻底不可用。")
    print("  ⚠ 这是**无遮挡全球**的 CV，逐探针还要乘该探针的天空可见度倒数开根——"
          "被几何挡得越多的探针越噪。定判据阈值前须按探针重测。")

    # ── ①e 粗面（二十面体）天空表示：80 个面到底够不够 ────────────────────────
    # 【本轮新机制唯一的承重假设，而它此前只是我从 SH9 带宽**推**的，没测过】
    # 两条前提都要实测：
    #   (a) **能量守恒**：太阳整个落进某个面、能量不许从采样缝里漏
    #       ⟹ 逐面均值**不许**靠"在面上打几个点"求（太阳 0.5°，必然漏），
    #          必须把等距柱状图**按面积分箱归面**，能量由构造守恒。
    #   (b) **角尺度够细**：粗面的角尺度必须显著小于 SH9 能表达的 30–40°，否则粗化自己丢信息。
    # 对照基准 = ① 已收敛的细网格求积（8× 与 16× 差 1.2e-3）。
    n0e = math.sqrt(sum(v * v for v in ana[0]))      # DC 模，误差列的统一分母
    PHI = (1.0 + 5.0 ** 0.5) / 2.0
    IC0 = [(-1, PHI, 0), (1, PHI, 0), (-1, -PHI, 0), (1, -PHI, 0),
           (0, -1, PHI), (0, 1, PHI), (0, -1, -PHI), (0, 1, -PHI),
           (PHI, 0, -1), (PHI, 0, 1), (-PHI, 0, -1), (-PHI, 0, 1)]
    IF0 = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11),
           (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6), (7, 1, 8),
           (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9),
           (4, 9, 5), (2, 4, 11), (6, 2, 10), (8, 6, 7), (9, 8, 1)]

    def unit(v):
        nrm = math.sqrt(v[0] ** 2 + v[1] ** 2 + v[2] ** 2)
        return (v[0] / nrm, v[1] / nrm, v[2] / nrm)

    def cross(a, b):
        return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                a[0] * b[1] - a[1] * b[0])

    def dot(a, b):
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]

    def icosa(level: int):
        """二十面体细分 level 次 → 单位球面三角形（20·4^level 枚），中点缓存保证无缝。"""
        verts = [unit(v) for v in IC0]
        faces = list(IF0)
        for _ in range(level):
            cache, nf = {}, []

            def mid(i, j):
                key = (i, j) if i < j else (j, i)
                if key not in cache:
                    a, b = verts[i], verts[j]
                    cache[key] = len(verts)
                    verts.append(unit((a[0] + b[0], a[1] + b[1], a[2] + b[2])))
                return cache[key]

            for a, b, c in faces:
                ab, bc, ca = mid(a, b), mid(b, c), mid(c, a)
                nf += [(a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca)]
            faces = nf
        return [(verts[a], verts[b], verts[c]) for a, b, c in faces]

    def solid_angle(tri):
        """单位球面三角形的立体角（Van Oosterom–Strackee）。"""
        a, b, c = tri
        num = dot(a, cross(b, c))
        den = 1.0 + dot(a, b) + dot(b, c) + dot(c, a)
        return abs(2.0 * math.atan2(num, den))

    def face_sky(level: int):
        """按面积分箱把 env 归入粗面，求能量守恒的逐面均值辐亮度，再投影 SH9。"""
        tris = icosa(level)
        ntri = len(tris)
        planes = [[cross(t[k], t[(k + 1) % 3]) for k in range(3)] for t in tris]
        e_sum = [[0.0, 0.0, 0.0] for _ in range(ntri)]
        w_sum = [0.0] * ntri
        d_sum = [[0.0, 0.0, 0.0] for _ in range(ntri)]
        nb = 16                                     # 分箱粒度：能量守恒由 ① 的收敛性背书
        nbn, mbn = W // nb, H // nb
        imgbn = box_downsample(nb)[2]
        dbin = 2.0 * PI * PI / (nbn * mbn)
        miss = 0
        bins = []                                     # (方向, dΩ, 钳后 RGB, 所属面)
        for by in range(mbn):
            th = PI * (by + 0.5) / mbn
            st, ct = math.sin(th), math.cos(th)
            if st <= 0.0:
                continue
            for bx in range(nbn):
                lon = 2.0 * PI * (bx + 0.5) / nbn - PI
                p = (math.sin(lon) * st, ct, -math.cos(lon) * st)
                fi = -1
                for k in range(ntri):
                    pl = planes[k]
                    if dot(pl[0], p) >= 0.0 and dot(pl[1], p) >= 0.0 and dot(pl[2], p) >= 0.0:
                        fi = k
                        break
                if fi < 0:
                    miss += 1
                c = imgbn[by * nbn + bx]
                dw = dbin * st
                if fi >= 0:
                    for ch in range(3):
                        e_sum[fi][ch] += c[ch] * dw
                        d_sum[fi][ch] += p[ch] * dw
                    w_sum[fi] += dw
                bins.append((p, dw, c, fi))
        out = [[0.0, 0.0, 0.0] for _ in range(9)]
        for k in range(ntri):
            if w_sum[k] <= 0.0:
                continue
            d = unit(tuple(v / w_sum[k] for v in d_sum[k]))     # 能量加权面心
            # 🔴 面内把 Y_l 当常数 ⟹ ∫_面 L·Y_l dω = Y_l(d_f)·∫_面 L dω = Y_l(d_f)·E_f。
            #    **不乘立体角**：乘了就等于引入 (几何Ω / 分箱W) 这个野因子——第一版正是
            #    这么错的，表现为"面越多 c0 越差"（0.21%→1.49%→3.20%），而 c0 按构造必须恒等。
            #    立体角只在 `ΣΩ/4π ≈ 1` 那一列当**独立守恒检查**用，不参与投影。
            for l in range(9):
                y = sh9(l, d[0], d[1], d[2])
                for ch in range(3):
                    out[l][ch] += e_sum[k][ch] * y
        # 几何立体角之和：这才是**验二十面体铺装**的独立检查（分箱和验的是等距柱状网格，
        # 两者不是一回事——第一版把分箱和当成前者，等于这条检查一直在验错东西）。
        om_sum = sum(solid_angle(t) for t in tris)

        # ── 第二种用法的误差：粗面**只替换辐亮度函数**，不替换积分 ──────────────
        # 烘焙真正付得起的形态是这个：每条 miss 射线的 L 改成查"该方向所在面的均值辐亮度"，
        # SH 累加仍逐射线做（`acc[l] += L·Y_l(d)`，与现有代码同形）。
        # 于是误差 = ∫ L̄_face(ω)·Y_l dω − ∫ L(ω)·Y_l dω，是**分段常数辐亮度**的误差，
        # 而不是上面那个"整面能量堆到面心"的误差。两者差很多，必须分开量。
        out_pc = [[0.0, 0.0, 0.0] for _ in range(9)]
        for (p, dw, c, fi) in bins:
            if fi < 0 or w_sum[fi] <= 0.0:
                continue
            for ch in range(3):
                lr = e_sum[fi][ch] / w_sum[fi]
                for l in range(9):
                    out_pc[l][ch] += lr * sh9(l, p[0], p[1], p[2]) * dw
        # 逐面均值辐亮度 + 定位器：给 ② 用（"烘焙若改用粗面表，会算出什么"）。
        mean = [(e_sum[k][0] / w_sum[k], e_sum[k][1] / w_sum[k], e_sum[k][2] / w_sum[k])
                if w_sum[k] > 0.0 else (0.0, 0.0, 0.0) for k in range(ntri)]

        def locate(p):
            """方向 → 所属面号。与上面分箱**同一套判据**，不许有第二份实现。

            ⚡ 带缓存：烘焙射线由 `gridGoldenRay(i)` 生成，**只依赖 i**、每枚探针共用同一组
            方向 ⟹ 262144 条射线实际只有 1024 个不同方向，缓存命中率 ~99.6%。
            """
            key = (round(p[0], 6), round(p[1], 6), round(p[2], 6))
            hit = _loc_cache.get(key)
            if hit is not None:
                return hit
            for k in range(ntri):
                pl = planes[k]
                if dot(pl[0], p) >= 0.0 and dot(pl[1], p) >= 0.0 and dot(pl[2], p) >= 0.0:
                    _loc_cache[key] = k
                    return k
            _loc_cache[key] = -1
            return -1

        _loc_cache = {}

        return out, out_pc, ntri, miss, om_sum, mean, locate

    # ── 方案 E：经纬粗网格。测它的理由很具体：二十面体在着色器里定位要扫 320×3 次
    #    点乘，经纬网格定位 = 两次浮点取整（O(1)）。能量守恒对两者同样成立（都是面积
    #    分箱），我却**没测经纬的粗化误差就否掉了它**——只因为它格子不均匀。
    #    格子不均会不会真的更差，是要测的问题，不是可以推的前提。
    def latlon_sh(f: int):
        """面积盒式降到 (W/f)×(H/f) 的经纬网格，再按分段常数积分出 SH9（B 形态）。"""
        n, m, img = box_downsample(f)
        out = [[0.0, 0.0, 0.0] for _ in range(9)]
        dbin = 2.0 * PI * PI / (n * m)
        e_tot, e_mx = 0.0, 0.0
        for by in range(m):
            th = PI * (by + 0.5) / m
            st, ct = math.sin(th), math.cos(th)
            for bx in range(n):
                lon = 2.0 * PI * (bx + 0.5) / n - PI
                p = (math.sin(lon) * st, ct, -math.cos(lon) * st)
                dw = dbin * st
                c = img[by * n + bx]
                e = (c[0] + c[1] + c[2]) * dw          # 🔴 占能必须按面积加权：
                e_tot += e                              #    极区格子小但 dΩ 小得多，
                e_mx = max(e_mx, e)                     #    不加权会把极区暗格当成"最亮"
                for l in range(9):
                    y = sh9(l, p[0], p[1], p[2])
                    for k in range(3):
                        out[l][k] += c[k] * y * dw
        return out, n, m, (e_mx / e_tot if e_tot else 0.0)

    print(f"\n════ 方案 E：经纬粗网格（着色器定位 = 两次取整，vs 二十面体扫 320 面）════")
    print(f"  {'网格':<10} {'格子数':>7} {'赤道角尺度':>11} {'B 粗化':>9} {'B 总误差':>10} "
          f"{'最亮格占能':>11}")
    for f in (512, 256, 128, 64, 32):
        esh, n, m, share = latlon_sh(f)
        wA = max(math.sqrt(sum((esh[l][k] - ana[l][k]) ** 2 for k in range(3)))
                 for l in range(9)) / n0e
        w8 = max(math.sqrt(sum((esh[l][k] - ana8[l][k]) ** 2 for k in range(3)))
                 for l in range(9)) / n0e
        print(f"  {str(n) + 'x' + str(m):<10} {n * m:>7} {360.0 / n:>10.1f}° "
              f"{w8 * 100:>8.2f}% {wA * 100:>9.2f}% {share * 100:>10.2f}%")
    print("  粗化 = 对同为分箱表示的 ana8 比（答「多少格才够」）；"
          "总误差 = 对 8× 细参照比（答「这张表准不准」）。")

    print(f"\n════ ①e 粗面（二十面体）天空表示 vs 细网格求积 ════")
    print(f"  {'细分':<6} {'面数':>6} {'面角尺度':>10} {'c0 恒等':>10} "
          f"{'A 总误差':>10} {'B 总误差':>10} {'B 粗化':>10} {'ΣΩ/4π':>10}")
    print("        总误差 = 对 8× 细参照比（粗化 + 分箱，回答「这张表准不准」）")
    print("        粗化   = 对**同为 16× 分箱**的 ana8 比（回答「多少面才够」，判据用它）")
    print("        🔴 第一版把这两组列标题贴反了（wA/wB 是总误差却标成粗化，cB 反之）——")
    print("           症状是「粗化误差反而小于总误差、且不随面数下降」，看着像物理像 bug。")
    print("        A = 整面能量堆到面心一个点（烘焙付不起这种形态，列它只为对照）")
    print("        B = 粗面**只替换辐亮度函数**、SH 仍逐射线累加（烘焙真正能用的形态）")
    face_rows = []
    face_c0_err = 0.0
    face_tab = {}                                     # 级数 → (逐面均值, 定位器)，给 ①g 复用
    for lvl, label in ((0, "0 级"), (1, "1 级"), (2, "2 级"), (3, "3 级")):
        fsh, fpc, ntri, miss, wtot, mean, locate = face_sky(lvl)
        face_tab[lvl] = (mean, locate)                # 🔴 必须在此留存：①e 之后循环变量会漂到
        #    最后一级（1280 面），事后取 = 拿错一级（本轮已犯过一次同类错）
        deg = math.degrees(math.sqrt(4.0 * PI / ntri))
        # 🔴 c0 恒等这条**不变量**必须对**同分箱**的参照比（ana8 = 16× 盒式，与 face_sky 内部
        #    的 nb=16 一致）。拿更细的 ana（8×）比，差里混着 1.2e-3 的分箱差，会把「代码对不对」
        #    误判成「精度不够」——第一版就是这么红的（实得 1.22e-3，恰等于分箱差）。
        c0rel = abs(fsh[0][0] - ana8[0][0]) / abs(ana8[0][0])
        n0 = math.sqrt(sum(v * v for v in ana[0]))

        def worst_over(t, ref):
            # 🔴 两个问题必须分开答，混在一起会把分箱误差误记成粗化误差：
            #     对 ana8（同为 16× 分箱）比 = **纯粗化误差**，回答"320 面够不够"
            #     对 ana （8× 更细分箱）比 = **粗化 + 分箱**的总误差，回答"这张表准不准"
            #    第一版只报了后者，于是 3 级(1280 面) 相对 2 级(320 面) 几乎不降
            #    （5.28% → 4.71%），看着像"粗化收敛到 4.7% 就停了"，
            #    其实是**分箱地板**——同一个坑刚在 c0 上踩过并修了，却没推广到高阶项。
            return max(math.sqrt(sum((t[l][ch] - ref[l][ch]) ** 2 for ch in range(3)))
                       for l in range(9)) / n0

        wA, wB = worst_over(fsh, ana), worst_over(fpc, ana)
        cA, cB = worst_over(fsh, ana8), worst_over(fpc, ana8)
        # c0fine：表总能量 vs **细**参照的偏离。c0 是能量的线性度量，所以这一列就是
        # 「粗面表有没有丢能量」——分箱或定位错配会先在这里露出来，比看系数误差灵敏得多。
        c0fine = abs(fsh[0][0] - ana[0][0]) / abs(ana[0][0])
        face_rows.append((label, ntri, deg, c0rel, wA, wtot / (4.0 * PI), miss, fsh, wB, fpc,
                          cA, cB, c0fine))
        face_c0_err = max(face_c0_err, c0rel)
        # 诊断「残差住在哪一面」：最亮那一面占总能量的比例。太阳是 δ 状特征，
        # 若它一面就占掉可观能量，那粗化误差的收敛速度由它决定，加面数只能慢慢磨。
        mx, tot_e = 0.0, 0.0
        for k in range(ntri):
            s3 = sum(mean[k])
            tot_e += s3
            mx = max(mx, s3)
        share = mx / tot_e if tot_e > 0.0 else 0.0
        print(f"  {label:<6} {ntri:>6} {deg:>9.1f}° {c0rel:>10.2e} {wA * 100:>9.2f}% "
              f"{wB * 100:>9.2f}% {cB * 100:>9.2f}% {wtot / (4.0 * PI):>10.6f}"
              f"   最亮面占能 {share * 100:5.2f}%"
              + ("   🔴 有 bin 未落进任何面" if miss else ""))
    print("  ⚠ `ΣΩ/4π ≈ 1` 验**二十面体铺装**（几何立体角和）、`c0 恒等` 验**代码对不对**；"
          "\n     两者都是构造性不变量——破了就是算错，没有「再细分一点就好」的余地。")
    print("  ⚠ 粗化误差是**系统性**的（加样本不收敛），必须显著小于 ①c 锚点的下限 4.6%，"
          "\n     否则会被误读成「锚点说没问题」。")

    _, ntri1, deg1, _, wA1, _, miss1, fsh1, wB1, fpc1, cA1, cB1, _c0f1 = face_rows[2]
    print(f"\n  2 级（320 面，设计候选）逐系数 vs 细网格求积（r 通道；误差对 DC={ana[0][0]:.4f} 归一）：")
    print(f"  {'阶':<5} {'细网格':>11} {'A 堆面心':>11} {'B 换辐亮度':>12} "
          f"{'A 占 DC':>9} {'B 占 DC':>9}")
    for l in range(9):
        dA = abs(fsh1[l][0] - ana[l][0]) / n0 * 100.0
        dB = abs(fpc1[l][0] - ana[l][0]) / n0 * 100.0
        print(f"  l={l:<3} {ana[l][0]:>11.5f} {fsh1[l][0]:>11.5f} {fpc1[l][0]:>12.5f} "
              f"{dA:>8.2f}% {dB:>8.2f}%")
    # 🔴 天空项用 **①g 现场选出的表示**（`lrep_best`），不再手抄级别——见 ①g 末尾的理由。
    #    接线时这一行的选择要落进引擎：`rgl/env_sh.cppm::skyCoarseGrid` 是经纬形态的实现，
    #    若本工具选中的是二十面体，则引擎侧需要另一份形态（**尚未实现**，见债-173）。
    # ── ①f 🔴 有真值的对比：解析遮挡函数下的掩模积分 ──────────────────────────
    # 前面所有对比都缺同一件东西：**逐探针没有真值**，于是"C 与表差 29%"只说明
    # 它们**不一样**，不说明谁**更准**。但遮挡函数可以解析给定（半球、窄锥），
    # 那样 ∫_V L·Y_l dω 就能在细网格上直接积出来当**真值**。
    # 三种 L 表示在**同一套细网格、同一个掩模**上积，掩模自身的求积误差三者共担、
    # 在比较中抵消 ⟹ 剩下的差异纯粹是"辐亮度表示"的差别。这是本轮第一次能判准。
    nT, mT, imgT = box_downsample(8)                    # 真值网格 512×256
    # 四档粗格一次测完：V=1 那一行已被证明**区分度最差**，只报它会把选型带偏，
    # 所以档位要铺开、且判据看掩模行而不是全球行。
    nE1, mE1, imgE1 = box_downsample(128)               # 32×16
    nE2, mE2, imgE2 = box_downsample(64)                # 64×32
    nE3, mE3, imgE3 = box_downsample(32)                # 128×64
    nE4, mE4, imgE4 = box_downsample(16)                # 256×128（= ana8 的源）
    # 太阳方向 = 细网格上最亮的那一格（本图动态范围 291519×，最亮格就是它）
    bi = max(range(len(imgT)), key=lambda j: sum(imgT[j]))
    bx0, by0 = bi % nT, bi // nT
    th0 = PI * (by0 + 0.5) / mT
    lon0 = 2.0 * PI * (bx0 + 0.5) / nT - PI
    sun = (math.sin(lon0) * math.sin(th0), math.cos(th0), -math.cos(lon0) * math.sin(th0))

    def _cone(axis, cos_h):
        return lambda p: (p[0] * axis[0] + p[1] * axis[1] + p[2] * axis[2]) >= cos_h

    MASKS = (
        ("全球 V=1", lambda p: True),
        ("上半球", lambda p: p[1] > 0.0),
        ("侧半球 x>0", lambda p: p[0] > 0.0),
        ("太阳锥 5°", _cone(sun, math.cos(math.radians(5.0)))),
        ("非太阳锥", lambda p: not (p[0] * sun[0] + p[1] * sun[1] + p[2] * sun[2])
                               >= math.cos(math.radians(5.0))),
    )
    wgtT = 2.0 * PI * PI / (nT * mT)
    REPS = ("真值", "C 带限", "E 32x16", "E 64x32", "E 128x64", "E 256x128")
    acc = {name: {r: [[0.0] * 3 for _ in range(9)] for r in REPS} for name, _ in MASKS}
    for by in range(mT):
        th = PI * (by + 0.5) / mT
        st, ct = math.sin(th), math.cos(th)
        if st <= 0.0:
            continue
        ey1, ey2 = by * mE1 // mT, by * mE2 // mT
        ey3, ey4 = by * mE3 // mT, by * mE4 // mT
        for bx in range(nT):
            lon = 2.0 * PI * (bx + 0.5) / nT - PI
            sx, cz = math.sin(lon) * st, -math.cos(lon) * st
            p = (sx, ct, cz)
            dw = wgtT * st
            ex1, ex2 = bx * nE1 // nT, bx * nE2 // nT
            ex3, ex4 = bx * nE3 // nT, bx * nE4 // nT
            lt = imgT[by * nT + bx]
            lc = eval_sh9(ana, sx, ct, cz)
            le1 = imgE1[ey1 * nE1 + ex1]
            le2 = imgE2[ey2 * nE2 + ex2]
            le3 = imgE3[ey3 * nE3 + ex3]
            le4 = imgE4[ey4 * nE4 + ex4]
            yy = [sh9(l, sx, ct, cz) for l in range(9)]
            for name, mf in MASKS:
                if not mf(p):
                    continue
                a = acc[name]
                t3, c3 = a["真值"], a["C 带限"]
                e3, f3 = a["E 32x16"], a["E 64x32"]
                g3, h3 = a["E 128x64"], a["E 256x128"]
                for l in range(9):
                    yw = yy[l] * dw
                    for k in range(3):
                        t3[l][k] += lt[k] * yw
                        c3[l][k] += lc[k] * yw
                        e3[l][k] += le1[k] * yw
                        f3[l][k] += le2[k] * yw
                        g3[l][k] += le3[k] * yw
                        h3[l][k] += le4[k] * yw

    tru = {name: acc[name]["真值"] for name, _ in MASKS}   # ①g 的真值来源
    print(f"\n════ ①f 🔴 有真值的对比：解析遮挡函数下的掩模积分（误差对各自真值 DC 归一）════")
    print(f"  太阳方向 = 细网格最亮格 ({sun[0]:+.3f} {sun[1]:+.3f} {sun[2]:+.3f})；"
          f"三种表示共用同一套细网格与掩模")
    print(f"  {'遮挡形态':<12} {'真值 c0':>9} {'C 带限':>9} {'E32x16':>9} {'E64x32':>9} "
          f"{'E128x64':>9} {'E256x128':>10}")
    mask_err = {}
    for name, _ in MASKS:
        a = acc[name]
        d0 = math.sqrt(sum(v * v for v in a["真值"][0]))

        def err(rep):
            if d0 <= 1e-12:
                return 0.0
            return max(math.sqrt(sum((a[rep][l][k] - a["真值"][l][k]) ** 2 for k in range(3)))
                       for l in range(9)) / d0

        mask_err[name] = tuple(err(r) for r in REPS[1:])
        print(f"  {name:<12} {a['真值'][0][0]:>9.5f} " +
              "".join(f"{err(r) * 100:>8.2f}%" for r in REPS[1:]))
    print("  ⚠ 这一张表回答的是**谁更准**（有真值），前面 ② 那张回答的只是**谁和谁不一样**。")
    print("  ⚠ 掩模会**破坏抵消**：L_sh9 − L 是零均值的尖峰差，V=1 时积分为 0，"
          "\n     一旦 V 只盖住它的一部分，低阶系数就会吃到 |Δ| 的量级而非 0。")

    # 划分可加性：5° 锥与其余集构成球的一个划分 ⟹ 两者积分相加必须逐系数等于全球。
    # 这是 ①f **自己的**构造性不变量（抓掩模写错 / 索引错位），不是"精度够不够"。
    d0g = math.sqrt(sum(v * v for v in acc["全球 V=1"]["真值"][0]))
    mask_add_err = 0.0
    for rep in REPS:
        for l in range(9):
            for k in range(3):
                d = (acc["太阳锥 5°"][rep][l][k] + acc["非太阳锥"][rep][l][k]
                     - acc["全球 V=1"][rep][l][k])
                mask_add_err = max(mask_add_err, abs(d) / d0g)
    print(f"  划分可加性残差（锥 + 余集 − 全球，逐系数最大）= {mask_add_err:.2e}")

    # ── ①g 🔴 用**烘焙自己的 1024 条方向**当估计器重做选型 ──────────────────────
    # ①f 在 512×256 细网格上积 `∫_V L̄ Y_l dω`——那里**每格都有权重**，粗表永远不会漏太阳。
    # 但烘焙不是细网格积分，它是**固定的一组方向**：
    #     est = (4π/N) · Σ_{i ∈ V} L̄_cell(d_i) · Y_l(d_i)
    # E 128×64 = 8192 格 ÷ 1024 条 = **每格 0.125 条** ⟹ 太阳那格大概率一条都没有
    # ⟹ 它的能量整个不进和。实测印证：E128×64 交出 1.0007，与直接采样的 0.9858 几乎相同，
    # 而 320 面（每面 3.2 条）交出 2.223。**格子越细越退化成采样。**
    # ⟹ ①f 答的是「粗表示逼近真函数逼近得多好」，本刀要的是「固定 1024 条方向下，
    #    哪个表示把太阳的能量送进和里」。**前者对后者没有授权。**
    # 这里把两者合起来：真值仍用细网格（解析掩模 ⟹ 可积），**估计器换成烘焙那组方向**。
    dirs = []
    for i in range(R):
        _, _, _, dx, dy, dz = struct.unpack_from("<6f", rays, i * 24)
        nrm = math.sqrt(dx * dx + dy * dy + dz * dz)
        dirs.append((dx / nrm, dy / nrm, dz / nrm))
    YD = [[sh9(l, d[0], d[1], d[2]) for l in range(9)] for d in dirs]

    def mk_latlon(f):
        n, m, img = box_downsample(f)

        def rep(d):
            t = 0.5 - math.asin(max(-1.0, min(1.0, d[1]))) / PI
            u = (math.atan2(d[0], -d[2]) + PI) / (2.0 * PI)
            iy = min(int(t * m), m - 1)
            ix = min(int(u * n), n - 1)
            return img[iy * n + ix]
        return rep

    def mk_face(lvl):
        mean, locate = face_tab[lvl]

        def rep(d):
            fi = locate(d)
            return None if fi < 0 else mean[fi]
        return rep

    REPS = [("直接采样", lambda d: sample(px, W, H, d[0], d[1], d[2])),
            ("C 带限", lambda d: eval_sh9(ana, d[0], d[1], d[2]))]
    for fct, lab in ((512, "E 8x4"), (256, "E 16x8"), (128, "E 32x16"), (64, "E 64x32"),
                     (32, "E 128x64"), (16, "E 256x128")):
        REPS.append((lab, mk_latlon(fct)))
    for lv, lab in ((0, "二十面体 20"), (1, "二十面体 80"), (2, "二十面体 320"),
                    (3, "二十面体 1280")):
        REPS.append((lab, mk_face(lv)))

    print(f"\n════ ①g 🔴 估计器换成烘焙那 {len(dirs)} 条方向（真值仍 = ①f 细网格）════")
    print(f"  {'表示':<14} " + " ".join(f"{n[:9]:>10}" for n, _ in MASKS))
    est_err = {}
    for lab, lrep in REPS:
        row = []
        for name, mf in MASKS:
            t = tru[name]
            d0m = math.sqrt(sum(v * v for v in t[0]))
            acc_e = [[0.0, 0.0, 0.0] for _ in range(9)]
            for k, d in enumerate(dirs):
                if not mf(d):
                    continue
                c = lrep(d)
                if c is None:
                    continue
                for l in range(9):
                    yw = YD[k][l]
                    for ch in range(3):
                        acc_e[l][ch] += c[ch] * yw
            sc_e = 4.0 * PI / len(dirs)
            row.append(max(math.sqrt(sum((acc_e[l][ch] * sc_e - t[l][ch]) ** 2 for ch in range(3)))
                           for l in range(9)) / d0m)
        est_err[lab] = row
        print(f"  {lab:<14} " + " ".join(f"{e * 100:>9.2f}%" for e in row))
    print("  🔴 与 ①f 的关键差别：格子细到装不下采样方向时，太阳的能量**根本不进和**，")
    print("     误差重新变大 ⟹ 存在一个「最粗表示赢」的最优粒度，**不是越细越好**。")
    print("     ①f 那张表看不出这一点（它在细网格上积分，每格都有权重，永不漏太阳）。")

    # 🔴 选型**在此推导**，不在别处抄。第一版把「E 128×64」写死进 ②/③，于是表示一选错，
    #    债-172 的量级读数跟着错（1.483 vs 真实约 3.7）——单一来源不承重、访问路径必须
    #    消费那个来源（AGENTS 哲学第 1 条）。判据取**三个现实掩模**的最大：
    #    上半球 / 侧半球 / 非太阳锥。5° 太阳锥是人为的极端构型（真实探针不会只看见
    #    一个 5° 锥），拿它参与最小化会让选型去讨好一个不存在的场景。
    REALISTIC = (1, 2, 4)
    order = sorted(range(len(REPS)), key=lambda k: max(est_err[REPS[k][0]][j] for j in REALISTIC))
    best_k = order[0]
    best_lab, lrep_best = REPS[best_k]
    print(f"\n  🏆 按三个现实掩模的最大误差排序（前 5）：")
    for k in order[:5]:
        e = est_err[REPS[k][0]]
        print(f"     {REPS[k][0]:<14} 取三掩模最大 {max(e[j] for j in REALISTIC) * 100:>6.2f}%"
              f"   （半球 {e[1] * 100:.2f}% / 侧 {e[2] * 100:.2f}% / 非太阳锥 {e[4] * 100:.2f}%）")
    print(f"  ⟹ ②/③ 的天空项一律用 **{best_lab}**（本 env 实测最优，不是先验挑的）")
    print(f"  ⚠ 但**最好的也有 {max(est_err[best_lab][j] for j in REALISTIC) * 100:.1f}%**，"
          f"而「直接采样」是 {est_err['直接采样'][1] * 100:.0f}%（半球）。")
    print("     ⟹ 真正的瓶颈不是表示，是**烘焙只有 1024 条方向**：换任何表示都下不到 ~8% 以下。")
    print("     表示只能把「整个丢掉」救回「差十几个百分点」；再往下要动的是射线集。")

    dropped = [[0.0, 0.0, 0.0] for _ in range(9)]     # 全体探针平均的「被丢掉」项
    # 🔴 两份「被丢掉」要分开：
    #   dropped     = 拿黄金螺旋方向去**采真图**求的（第一版，怀疑是下限——螺旋可能整个漏掉太阳）
    #   dropped_tab = 烘焙若改用**粗面表**会算出的（能量守恒，不依赖采样命中）
    # 两者的差就是「螺旋漏了多少」，也是债-172 那个 0.986 到底能不能信的答案。
    dropped_tab = [[0.0, 0.0, 0.0] for _ in range(9)]
    #   dropped_sh9 = 烘焙若改用**方案 C**（把 env 的 SH9 展开成方向函数）会算出的。
    #   C 比粗面表便宜一个量级（27 个 float + 9 次 FMA，且那份 SH 已在显存里），
    #   疑似代价是太阳被带限抹平——在**部分遮挡**的探针上会少算太阳那一份。差多少要测。
    dropped_sh9 = [[0.0, 0.0, 0.0] for _ in range(9)]
    per_probe = []          # 逐探针 (天空可见度, C 相对表的 27 系数最大偏离/表 DC)
    bake = [[0.0, 0.0, 0.0] for _ in range(9)]        # 全体探针平均的烘焙输出
    tab_miss = 0
    zero_hit = 0
    hit_total = 0
    for p in range(probe_count):
        cb = cells[p * 108:(p + 1) * 108]
        cf = struct.unpack("<27f", cb)
        for l in range(9):
            for k in range(3):
                bake[l][k] += cf[l * 3 + k]
        tab_p = [[0.0, 0.0, 0.0] for _ in range(9)]
        sh9_p = [[0.0, 0.0, 0.0] for _ in range(9)]
        for i in range(R):
            idx = p * R + i
            ox, oy, oz, dx, dy, dz = struct.unpack_from("<6f", rays, idx * 24)
            inst = struct.unpack_from("<I", hits, idx * 4)[0]
            if inst != 0:
                hit_total += 1
                continue
            c = sample(px, W, H, dx, dy, dz)
            # 🔴 Y 基只算一次给三条路共用（原先每条路各调一遍 sh9，纯浪费）
            yy = [sh9(l, dx, dy, dz) for l in range(9)]
            lc = eval_sh9(ana, dx, dy, dz)
            m = lrep_best((dx, dy, dz))
            if m is None:
                tab_miss += 1
            for l in range(9):
                y = yy[l]
                for k in range(3):
                    dropped[l][k] += c[k] * y
                    dropped_sh9[l][k] += lc[k] * y
                    sh9_p[l][k] += lc[k] * y
                    if m is not None:
                        dropped_tab[l][k] += m[k] * y
                        tab_p[l][k] += m[k] * y
        # 逐探针比较 C 与表：聚合 c0 会互相抵消，**GT 的 loss 是逐探针的**，必须看分布。
        n0t = math.sqrt(sum(v * v for v in tab_p[0]))
        if n0t > 1e-12:
            dmax = max(abs(sh9_p[l][k] - tab_p[l][k]) for l in range(9) for k in range(3))
            # 🔴 必须乘 4π/R 换成与 ana 同口径再存。不乘则 t/n0a ≈ 39，四只桶全空，
            #    逐探针表**一行都不打**而退出码照绿——"没输出"被读成"没问题"的又一个实例。
            per_probe.append((n0t * 4.0 * PI / R, dmax / n0t))
        if struct.unpack_from("<I", hits, p * R * 4)[0] == 0:
            # 该探针第一条射线就 miss；再确认整枚全 miss 才算「无遮挡」
            if all(struct.unpack_from("<I", hits, (p * R + i) * 4)[0] == 0 for i in range(R)):
                zero_hit += 1
    # ── 方案 C 的**免费强锚点**（一次验两件事）────────────────────────────────
    #   把 ana 展开成方向函数、再用烘焙那 R 条方向重新投影，应当**逐系数拿回 ana**：
    #   (a) 代码对不对——展开与投影若用了两套基或两种归一，这里立刻红；
    #   (b) **R 条方向对带限函数积分够不够**——L_sh9 带限，乘 Y_l 后最高 4 阶，
    #       1024 条黄金螺旋应当绰绰有余。**这条成立就是 C 能消掉太阳偏差的全部理由**：
    #       螺旋之所以漏太阳，是因为真 L 有 δ 状结构；换成带限 L 之后不再挑方向。
    rec = [[0.0, 0.0, 0.0] for _ in range(9)]
    for i in range(R):
        _, _, _, dx, dy, dz = struct.unpack_from("<6f", rays, i * 24)
        lc = eval_sh9(ana, dx, dy, dz)
        for l in range(9):
            y = sh9(l, dx, dy, dz)
            for k in range(3):
                rec[l][k] += lc[k] * y
    sc = 4.0 * PI / R
    n0a = math.sqrt(sum(v * v for v in ana[0]))
    idem = max(abs(rec[l][k] * sc - ana[l][k]) for l in range(9) for k in range(3)) / n0a

    scale = 4.0 * PI / R / probe_count
    for l in range(9):
        for k in range(3):
            dropped[l][k] *= scale
            dropped_sh9[l][k] *= scale
            dropped_tab[l][k] *= scale
            bake[l][k] /= probe_count
    # ── ①h 误差随射线数怎么衰减？决定「加射线」这一档要花多少 ──────────────────
    # 烘焙**已经有 4× 收敛阶梯**（`rtgi_bake.cppm` 落盘契约：rays.bin = 探针数 × 4R，
    # 且 golden 序列有**前缀性质**：低档 R 条 = 高档 4R 条的前 R 条；闭式侧已在用
    # `dev(R)/dev(4R) ≥ 1.5` 验 1/√N）。⟹ 同一份 .bin 里就装着两档，不用重烘就能量出
    # 「表示误差」与「采样误差」各自随 N 怎么走——而这正是「该换表示还是该加射线」的判据。
    # ── ①i 🔴 误差搬到**余弦卷积之后**（辐照度域）再量一遍
    # 验一句我写进 §5e 却**没测**的话：「三种表示吃同一个卷积，比较结论不受影响」。
    # 卷积对 l=2 阻尼到 0.25（A = [π, 2π/3×3, π/4×5]，逐字照 `scene.slang::irradianceSH`）。
    # 若误差主要住在高阶，卷积后排名就变 ⟹ ①g 选的型白选。
    # 更要紧：**辐照度才是要显示的量**，验收线只能定在这个域（债-175 答不出，正因 SH9 不是物理量）。
    A_L = (math.pi,
           2.0 * math.pi / 3.0, 2.0 * math.pi / 3.0, 2.0 * math.pi / 3.0,
           math.pi / 4.0, math.pi / 4.0, math.pi / 4.0, math.pi / 4.0, math.pi / 4.0)
    S3 = 1.0 / math.sqrt(3.0)
    NORMALS = ((1.0, 0.0, 0.0), (-1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, -1.0, 0.0),
               (0.0, 0.0, 1.0), (0.0, 0.0, -1.0),
               (S3, S3, S3), (-S3, S3, -S3), (S3, -S3, -S3), (-S3, -S3, S3))
    YN = [[sh9(l, n[0], n[1], n[2]) * A_L[l] for l in range(9)] for n in NORMALS]

    def irr(c, j):
        """余弦卷积后沿第 j 个法向的辐照度：E(n) = Σ_l A_l·c_l·Y_l(n)。"""
        return [sum(c[l][ch] * YN[j][l] for l in range(9)) for ch in range(3)]

    order_g = sorted((lab for lab, _ in REPS),
                     key=lambda x: max(est_err[x][j] for j in REALISTIC))
    rank_g = {lab: k + 1 for k, lab in enumerate(order_g)}
    print(f"\n════ ①i 🔴 同一个型，误差改在**辐照度域**量（余弦卷积之后）════")
    print(f"  {'表示':<14} " + " ".join(f"{n[:9]:>10}" for n, _ in MASKS) + "   ①g 系数域名次")
    irr_err = {}
    for lab, lrep in REPS:
        acc_by_mask = {}
        for name, mf in MASKS:
            acc_e = [[0.0, 0.0, 0.0] for _ in range(9)]
            for k, d in enumerate(dirs):
                if not mf(d):
                    continue
                c = lrep(d)
                if c is None:
                    continue
                for l in range(9):
                    yw = YD[k][l]
                    for ch in range(3):
                        acc_e[l][ch] += c[ch] * yw
            sc_e = 4.0 * PI / len(dirs)
            t = tru[name]
            scale = max(math.sqrt(sum(v * v for v in irr(t, j))) for j in range(len(NORMALS)))
            e = 0.0
            for j in range(len(NORMALS)):
                er = irr(acc_e, j)
                et = irr(t, j)
                d2 = sum((er[ch] * sc_e - et[ch]) ** 2 for ch in range(3))
                e = max(e, (math.sqrt(d2) / scale) if scale > 0.0 else 0.0)
            acc_by_mask[name] = e
        irr_err[lab] = [acc_by_mask[n] for n, _ in MASKS]
        print(f"  {lab:<14} " + " ".join(f"{v * 100:>9.2f}%" for v in irr_err[lab])
              + f"   {'':>12}#{rank_g[lab]}")
    best_irr = min((lab for lab, _ in REPS),
                   key=lambda k: max(irr_err[k][j] for j in REALISTIC))
    print("  🔴 表里是**辐照度域**误差，末列是 ①g（系数域）的名次。")
    print(f"  🏆 辐照度域最优 **{best_irr}**"
          f"（{max(irr_err[best_irr][j] for j in REALISTIC) * 100:.2f}%） vs "
          f"系数域最优 **{best_lab}**")
    same = best_irr == best_lab
    print(f"  {'✅ 两者一致 ⟹ §5e 那句「不受影响」侥幸没错（但仍不该不测就写进文档）' if same else '🔴 两者不一致 ⟹ §5e 那句断言是错的，选型须按本表重做'}")
    # 排名是否整体漂移（不只最优项）
    order_irr = sorted((lab for lab, _ in REPS), key=lambda k: max(irr_err[k][j] for j in REALISTIC))
    moved = [(lab, rank_g[lab], order_irr.index(lab) + 1) for lab, _ in REPS
             if abs(rank_g[lab] - (order_irr.index(lab) + 1)) >= 3]
    if moved:
        print("  ⚠ 名次漂移 ≥3 的表示：" + "、".join(f"{l} #{a}→#{b}" for l, a, b in moved))

    print(f"\n════ ①h 误差随射线数 N 的衰减（前缀性质 ⟹ 同一份 .bin 内的两档）════")
    print(f"  {'表示':<14} {'N=256':>10} {'N=1024':>10} {'比值':>8}   判读")
    for lab in ("直接采样", "C 带限", best_lab):
        lrep = dict(REPS)[lab]
        row = []
        for nn in (256, min(1024, len(dirs))):
            e = 0.0
            for name, mf in (MASKS[1], MASKS[2], MASKS[4]):     # 三个现实掩模取最大
                t = tru[name]
                d0m = math.sqrt(sum(v * v for v in t[0]))
                acc_e = [[0.0, 0.0, 0.0] for _ in range(9)]
                for k, d in enumerate(dirs[:nn]):
                    if not mf(d):
                        continue
                    c = lrep(d)
                    if c is None:
                        continue
                    for l in range(9):
                        yw = YD[k][l]
                        for ch in range(3):
                            acc_e[l][ch] += c[ch] * yw
                sc_e = 4.0 * PI / nn
                e = max(e, max(math.sqrt(sum((acc_e[l][ch] * sc_e - t[l][ch]) ** 2
                                             for ch in range(3))) for l in range(9)) / d0m)
            row.append(e)
        ratio = row[0] / row[1] if row[1] > 1e-12 else float("inf")
        # 三种形态要分开读，**别把悬崖当成"介于两者之间"**（第一版就是这么误标的）：
        #   ≈2   = 纯 1/√N 噪声 ⟹ 加射线有效
        #   ≈1   = 系统性偏差不收敛 ⟹ 加射线白花钱（直接采样正是这一类）
        #   ≫2   = **悬崖**：N 低于单元数时大量单元摊不到方向，能量整个不进和
        read = ("≈2 ⟹ 纯 1/√N 噪声，**加射线有效**" if 1.6 <= ratio <= 2.5 else
                ("≈1 ⟹ **不随 N 收敛 = 系统性偏差**，加射线白花钱，得换表示" if ratio < 1.25 else
                 f"≫2 ⟹ **悬崖**：N=256 时单元数 ≫ 射线数，大量单元摊不到方向、"
                 f"能量整个不进和（不是噪声变大，是估计器换了机制）"))
        print(f"  {lab:<14} {row[0] * 100:>9.2f}% {row[1] * 100:>9.2f}% {ratio:>7.2f}×   {read}")
    print("  🔴 本表最要紧的一行是**直接采样比值 ≈1**：太阳 0.5°、1024 条方向间距 11°，")
    print("     要可靠命中太阳得 ~10⁵ 条 ⟹ **加射线救不了直接采样**，粗表不是优化，")
    print("     是唯一付得起的解。而 ico 1280 在 N=256 崩到 278% 说明反过来也成立：")
    print("     **单元数不得明显超过射线数**。两个约束夹出可行域，选型必须在里面选。")

    print(f"\n════ ② 烘焙丢掉了什么（全体探针平均，未乘 intensity）════")
    print(f"  命中率 = {hit_total / nray * 100:.1f}%   全 miss 探针（无遮挡）= {zero_hit} 枚"
          + (f"   🔴 {tab_miss} 条射线定位失败" if tab_miss else ""))
    print(f"  烘焙交出的 c0        = {bake[0][0]:.6f} {bake[0][1]:.6f} {bake[0][2]:.6f}")
    print(f"  被记成 0 的天空 c0   = {dropped[0][0]:.6f} {dropped[0][1]:.6f} {dropped[0][2]:.6f}"
          f"   ← 黄金螺旋**采真图**求得")
    print(f"  同上，改用 {best_lab:<10}= {dropped_tab[0][0]:.6f} {dropped_tab[0][1]:.6f} "
          f"{dropped_tab[0][2]:.6f}   ← ①g 现场选中的表示，能量守恒求得")
    if dropped[0][0] != 0.0:
        ratio = dropped_tab[0][0] / dropped[0][0]
        print(f"  🔴 表 / 螺旋 = {ratio:.4f}"
              + ("  ⟹ 螺旋确实漏了东西，旧读数 0.986 是**下限**，真值更高" if ratio > 1.02 else
                 "  ⟹ 两者一致（差 < 2%）：天空是低频量，螺旋虽粗但**没漏掉有效能量**，"
                 "旧读数可用"))
    if bake[0][0] != 0.0:
        print(f"  🔴 比值 丢掉的天空 / 烘焙已有 = {dropped_tab[0][0] / bake[0][0]:.3f}"
              f"   （>1 ⟹ 丢的比留的多；这一行起用**守恒表**的数）")
    print(f"  同上，改用**方案 C** = {dropped_sh9[0][0]:.6f} {dropped_sh9[0][1]:.6f} "
          f"{dropped_sh9[0][2]:.6f}   ← 展开 env 的 SH9 求得（27 float + 9 FMA）")
    if dropped_tab[0][0] != 0.0:
        rcs = dropped_sh9[0][0] / dropped_tab[0][0]
        print(f"  🔴 C / 表 = {rcs:.4f}"
              + ("  ⟹ C 比表**少**能量：带限把太阳摊平，部分遮挡的探针吃不到那一份"
                 if rcs < 0.98 else
                 "  ⟹ C 与表在聚合口径上一致（差 < 2%）"))
    print(f"  🔴 方案 C 幂等锚点：展开 ana → 用烘焙 {R} 条方向重投影，"
          f"应逐系数拿回 ana（最大偏离 {idem * 100:.3f}% of DC）")
    print("     这一条同时验两件事：C 的代码对不对 + **这批方向对带限函数够不够**；"
          "\n     后者成立正是 C 能消掉太阳偏差的全部理由（带限函数不挑方向）。")
    print(f"  烘焙 c1（方向项）    = {bake[1][0]:.6f} {bake[2][0]:.6f} {bake[3][0]:.6f}")
    print(f"  丢掉的天空 c1        = {dropped[1][0]:.6f} {dropped[2][0]:.6f} {dropped[3][0]:.6f}")

    # ── 逐探针分布：聚合 c0 会互相抵消，而 GT 的 loss 是**逐探针**的 ──────────────
    # 按天空可见度分桶：C 的疑似缺陷（太阳被摊平）只在"太阳可见、但只占一小部分方向"
    # 的探针上出现，也就是**中等可见度**那一桶；全遮挡与全可见两桶它都对。
    # 可见度 = 该探针表 DC 的模 / 无遮挡 DC 的模（n0a 来自上面的幂等锚点段）。
    print(f"\n  逐探针：方案 C 相对 320 面表的 27 系数最大偏离（对表自身 DC 归一）")
    print(f"  {'天空可见度':<12} {'探针数':>7} {'中位':>8} {'p95':>8} {'最大':>8}")
    for lo, hi in ((0.0, 0.2), (0.2, 0.5), (0.5, 0.8), (0.8, 1.05)):
        b = sorted(v for (t, v) in per_probe if lo <= t / n0a < hi)
        if not b:
            continue
        med = b[len(b) // 2]
        p95 = b[min(len(b) - 1, int(0.95 * len(b)))]
        print(f"  [{lo:.1f},{hi:.1f})     {len(b):>7} {med * 100:>7.2f}% "
              f"{p95 * 100:>7.2f}% {b[-1] * 100:>7.2f}%")

    # ── ③ 自证：两条不相干的路必须同意 ───────────────────────────────────────
    print(f"\n════ ③ 债-172 的量级（未乘 intensity，天空项用 ①g 选中的 {best_lab}）════")
    vis = dropped_tab[0][0] / ana[0][0] if ana[0][0] else float("nan")
    print(f"  无遮挡天空 c0（求积）  = {ana[0][0]:.6f}")
    print(f"  被记成 0 的那部分 c0   = {dropped_tab[0][0]:.6f}   ⟹ **天空可见度 = {vis * 100:.1f}%**"
          f"（射线 miss 率 52.2%，但天空在近地平线更亮、那些方向恰被几何挡住 ⟹ 能量占比低于射线占比，"
          f"方向合理）")
    print(f"  烘焙实际交出的 c0      = {bake[0][0]:.6f}")
    if bake[0][0] != 0.0:
        print(f"  🔴 被丢掉 / 已有 = {dropped_tab[0][0] / bake[0][0]:.3f}"
              "   ⟹ 烘焙丢掉的天空项**比它交出的全部 GI 还大**")
    print(f"\n  按 §4.2 减法契约展开（conf=1）：最终 = ambient + (GI − IBL_diffuse)")
    print(f"    GI 含天空   ⟹ = GI_全                ✓")
    print(f"    GI 的 miss 记 0 ⟹ = GI_只弹面 = {bake[0][0]:.4f}，"
          f"而 ambient 侧的 c0 量级 = {ana[0][0] * INTENSITY:.4f}（×intensity）")
    print(f"  ⚠ 两者不同源（bake 吃 baseColor、天空吃 HDR 解码），比值受解码口径影响；"
          f"\n     绝对量级待与引擎自己的 env SH 对账后才可当判据。")

    # ── 判定：三条都必须是**退出码**，不是终端上一行红字 ──────────────────────
    cB2 = face_rows[2][11]                              # 2 级 = 320 面，B 形态的纯粗化误差
    c0fine2 = face_rows[2][12]                            # 同级的表总能量偏离
    # 本工具目前是"只报数"，但报的这三条是可判的：网格收敛、IS 阳性锚点、两条路一致。
    # 攒够信心后把它接进 `just tools-check`，接之前先确保它自己不会静默通过。
    checks = [
        ("积分网格收敛（8× 与 16× 的 c0 差 < 5e-3）", drift >= 5e-3, f"{drift:.2e}"),
        # 🔴 盒式路径必须与**全分辨率**基准也吻合。第一版这里差 ~5%，被解释成"盒式档钳到
        #    60000 而基准不钳"——那个解释是**错的**（钳制根本不属于这条路径）。钳去掉之后
        #    两者应当直接对上；再变成百分之几就说明上界钳制被人加回来了。
        ("盒式路径与全分辨率基准一致（< 5e-3；钳制回归护栏）",
         abs(ana[0][0] - ref) / abs(ref) >= 5e-3,
         f"{abs(ana[0][0] - ref) / abs(ref):.2e}"),
        (f"IS 阳性锚点（l=0 解析对照 z = {z_anchor:.2f} < 5）", z_anchor >= 5.0,
         f"z={z_anchor:.2f}"),
        ("IS 与求积两条路一致（最大 z < 5）", zmax >= 5.0, f"z={zmax:.2f}"),
        # 粗面表示的两条**构造性不变量**：c0 与面数无关必须恒等；二十面体几何立体角和必须 = 4π。
        # 它们不是"精度够不够"，是"代码对不对"——破了就是算错，没有"再细分一点就好"的余地。
        ("粗面 c0 恒等（三级最大偏离 < 1e-3）", face_c0_err >= 1e-3, f"{face_c0_err:.2e}"),
        ("二十面体几何立体角和 ΣΩ = 4π（偏离 < 1e-4）",
         max(abs(r[5] - 1.0) for r in face_rows) >= 1e-4,
         f"{max(abs(r[5] - 1.0) for r in face_rows):.2e}"),
        # 射线定位必须全部命中面：有定位失败就说明 `locate` 与分箱判据不一致（两份实现漂移）。
        ("烘焙射线全部能在选中的天空表里定位到单元（失败数 = 0）", tab_miss != 0, f"{tab_miss} 条"),
        # 🔴 这条红 = 本 env 在 1024 条方向下**根本不可积**（任何表示都救不回来）。
        #    它不是「精度差一点」，是「该动射线集了」的信号——阈值取 20%：①g 实测本 env
        #    最优表示 9.97%，直接采样 62%；20% 在两者之间，留出换 env 的余量。
        ("①g 最优表示的三个现实掩模最大误差 < 20%（否则该动射线集）",
         max(est_err[best_lab][j] for j in REALISTIC) >= 0.20,
         f"{max(est_err[best_lab][j] for j in REALISTIC) * 100:.2f}%"),
        # 🔴 阈值不是拍的，是**已经写在 ①c 的那个数的应用**：粗化误差是系统性的（加样本不收敛），
        #    一旦高于锚点探测下限 4.6%，它就落在所有判据的盲区里——不是"精度差一点"，是"没人守着"。
        # 🔴 判据理由修正（第一版写的是"粗化误差必须 < 锚点探测下限 4.6%"，**依据错了**）：
        #    那条下限管的是**未被检出的偏差**——怕它藏在判据盲区里。而粗化误差正是被本工具
        #    逐 env 算出来、打印出来的确定性量，不在盲区。拿"探测下限"去卡"已测出的模型代价"，
        #    等于要求一台仪器测不出自己的存在。
        #    真正该守的是两条别的：① 表不能**整个坏掉**（能量丢一半 = 分箱/定位错配，
        #    已由 `c0 恒等` 与 `ΣΩ=4π` 两条不变量兜住，这里只加一道粗筛）；
        #    ② 模型代价必须**被报出来**（见 ①e 表与 ③ 的"表/螺旋"比），且 GT 侧**不许**跟着
        #    换成粗表——那等于把烘焙少算的 2.26 倍天空能量从账上抹掉。
        ("粗化误差已报出且未出现量级崩坏（< 15%；真值见 ①e 表）", cB2 >= 0.15,
         f"{cB2 * 100:.2f}%"),
        ("粗面表总能量与细参照一致（< 2%；防分箱/定位错配丢能量）",
         c0fine2 >= 0.02, f"{c0fine2 * 100:.3f}%"),
        # 方案 C 的构造性不变量：带限函数展开再重投影必须拿回自己。破了 = 两套基/两种归一漂移，
        # 或这批方向对带限函数都不够（后者会直接推翻"C 不挑方向"的整个论证）。
        ("方案 C 幂等锚点（展开→重投影拿回 ana，偏离 < 0.5% of DC）",
         idem >= 0.005, f"{idem * 100:.3f}%"),
        # 🔴 有真值的判据：全球 V=1 时带限表示**必须**几乎精确（幂等性已证），
        #    所以这一条红 = ①f 的实现错，而不是"C 不够好"——它是 ①f 自己的阳性锚点。
        ("①f 阳性锚点：V=1 时 C 对真值误差 < 1%", mask_err["全球 V=1"][0] >= 0.01,
         f"{mask_err['全球 V=1'][0] * 100:.3f}%"),
        # ①f 自己的**构造性不变量**：5° 锥与它的余集是球的一个划分，
        # 所以两者积分相加必须逐系数等于全球。破了 = 掩模写错或索引错位。
        # （不做"我选的方案更准"那种判据——合法反例出现时它只会变红，不替选择背书。）
        ("①f 划分可加性：锥 + 余集 = 全球（偏离 < 1e-9）",
         mask_add_err >= 1e-9, f"{mask_add_err:.2e}"),
    ]
    bad = [f"{name}（实得 {val}）" for name, is_bad, val in checks if is_bad]
    print(f"\n════ 判定 ════")
    for name, is_bad, val in checks:
        print(f"  {'🔴 红：' + name + '（实得 ' + val + '）' if is_bad else '✅ 绿：' + name}")
    print(f"\n结论：{'FAIL —— ' + '；'.join(bad) if bad else 'PASS（天空参考求积可用，可进判据）'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
