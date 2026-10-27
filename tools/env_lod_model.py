#!/usr/bin/env python3
"""债-145 判据的闭式参考模型：env 预滤波亮斑的**角剖面**该长什么样（stdlib-only）。

## 为什么存在

`env_prefilter.comp.slang` 的逐样本 LOD 此前漏乘 4π（债-144，活了七天、判据全绿）。债-145 要
一条「能抓 LOD 标度错」的判据，而它**不能是**「把 shader 的式子在 CPU 再抄一遍」——债-138 那轮
CPU 同口径验证正是这么漏掉 4π 的（跑的是独立复刻的估计器，两侧常数不一致结构上验不出）。

本模型因此**不复刻估计器**，而是直接写它的**数学期望**：

    out(N) = ∫_{N·L>0} p(L|N) · (N·L) · src(L) dω_L ,   p(L|N) = D_GGX(γ/2, α) / 4

分母那一项 `Σ NoL / N` 的期望恰好是 **1**（`∫D(H)(N·H)dω_H = 1` 就是 GGX NDF 的归一化本身），
所以比值估计器在这里**没有分母**——这是本模型与 shader 最大的结构差异：shader 数样本，本模型
积分。γ 是 N 与 L 的夹角，H 是 N 与 L 的半向量 ⟹ **θ_H = γ/2**（叶形因此比 D 的半宽高 2 倍）。

## 三项出处各自独立（任何一项错了都能归因到那一项）

* 叶形 `D` = Heitz 归一化式，本文件自行求解，**不读 shader**（shader 只采样，不描述叶形）。
* 源 = 测试脚本写死的解析函数（常值 + 高斯太阳）。
* 🔴 **LOD 项就是被测对象**，所以它写成物理定义而不是抄代码：一个样本覆盖
  `saSample = 1/(N_s·pdf_L)`，源在 mip 级 m 的一个纹素覆盖 `saTexel·4^m`，两者相等那一级
  就是该读的那一级；`m = srcBase + lod_view`，`srcBase = level+1`（源视图看不到被写的那一级）。
  读取足迹的等效高斯 σ = `2^m·(90/W)/√12`（盒方差 = 宽²/12）。

## 判据形态

源与叶都关于太阳方向 S 旋转对称 ⟹ **剖面只依赖 γ_N = ∠(N,S)**。于是判据不是"比两张图"，
而是比一条一维曲线 `P(γ)`：GPU 实测按 ∠(texel,S) 分环平均，本模型给同角度的解析预测。
有界、不需要基线图像、对 LOD 标度单调，且失败信息直接点名"哪个角度不对"。

用法：`python3 tools/env_lod_model.py --w 256 --levels 3,5,7 --sigma-src 2.0 --delta 1.83`
"""

from __future__ import annotations

import argparse
import math

SAMPLE_COUNT = 256  # env_prefilter.comp.slang::SAMPLE_COUNT
SQRT2PI = math.sqrt(2.0 * math.pi)


# ── GGX 叶（Heitz 2014 归一化式）──────────────────────────────────────────────
def ggx_d(cos_h: float, roughness: float) -> float:
    """D(h) = α² / (π·(cos²θ_h·(α²−1)+1)²)，α = roughness² ⟹ α² = roughness⁴。

    归一化 ∫D(h)(n·h)dω_h = 1（本文件 `check_normalization` 自证这条，它是叶形的出处）。
    """
    a2 = roughness**4
    c2 = cos_h * cos_h
    d = c2 * (a2 - 1.0) + 1.0
    return a2 / (math.pi * d * d)


def check_normalization(roughness: float, n: int = 4000) -> float:
    """∫D(h)·cosθ_h·2π sinθ_h dθ_h 的数值积分（应 = 1）。模型自己的凭证，不是被测码的。"""
    s = 0.0
    for i in range(n):
        t0 = math.pi / 2.0 * i / n
        t1 = math.pi / 2.0 * (i + 1) / n
        f0 = ggx_d(math.cos(t0), roughness) * math.cos(t0) * math.sin(t0)
        f1 = ggx_d(math.cos(t1), roughness) * math.cos(t1) * math.sin(t1)
        s += 0.5 * (f0 + f1) * (t1 - t0)
    return 2.0 * math.pi * s


def pdf_l(cos_gamma: float, roughness: float) -> float:
    """p_L(L|N) = D(H)/4，θ_H = γ/2（V=N 时 H→L 的 Jacobian 恰为 1/4）。"""
    if cos_gamma <= 0.0:
        return 0.0
    half = math.cos(0.5 * math.acos(max(-1.0, min(1.0, cos_gamma))))
    return ggx_d(half, roughness) * 0.25


# ── 逐样本 LOD（被测对象的**物理定义**，不是代码）──────────────────────────────
def sa_texel(face_size: int) -> float:
    """一个 mip0 纹素的立体角：立方图 6 面各 W² 纹素铺满 4π 球面。"""
    return 4.0 * math.pi / (6.0 * face_size * face_size)


def abs_mip_of_sample(cos_gamma: float, roughness: float, level: int,
                      face_size: int, mip_levels: int, delta_lod: float = 0.0,
                      no_lod: bool = False) -> float:
    """一个落在 γ 处的样本**该读**的绝对 mip 级（连续值，含视图内钳位）。

    定义：样本覆盖 saSample = 1/(N_s·pdf_L)；mip 级 m 的一个纹素覆盖 saTexel·4^m；
    令两者相等解 m，再换算到视图内 LOD（视图起点 srcBase = level+1）并钳位，最后加回 srcBase。

    `no_lod=True` 返回 -inf（= 读取足迹为零，源不被糊），只用于给判据算「理想态」对照，
    它**不是**判据的期望值，是"这条判据到底在测什么"的自证基线。
    """
    if no_lod:
        return float("-inf")
    p = pdf_l(cos_gamma, roughness)
    if p <= 0.0:
        p = 1e-30
    sa_sample = 1.0 / (SAMPLE_COUNT * p)
    src_base = float(level + 1)
    src_max_lod = float(mip_levels - int(src_base)) - 1.0
    raw = 0.5 * math.log2(sa_sample / sa_texel(face_size)) - src_base
    lod = max(0.0, min(max(src_max_lod, 0.0), raw)) + delta_lod
    lod = max(0.0, min(max(src_max_lod, 0.0), lod))
    return src_base + lod


def box_sigma_deg(abs_mip: float, face_size: int) -> float:
    """在绝对 mip 级 abs_mip 上读的等效高斯 σ（度）：足迹 = 2^m 个 mip0 纹素，盒方差 = 宽²/12。"""
    box = (2.0**abs_mip) * (90.0 / face_size)
    return box / math.sqrt(12.0)


# ── 解析源 ───────────────────────────────────────────────────────────────────
def source(theta_deg: float, bg: float, amp: float, sigma_src_deg: float) -> float:
    """常值背景 + 高斯太阳。背景不是凑数：预滤波对常值**逐位不动** ⟹ 背景减除是精确的。"""
    return bg + amp * math.exp(-(theta_deg * theta_deg) / (2.0 * sigma_src_deg * sigma_src_deg))


def source_blurred(theta_deg: float, bg: float, amp: float, sigma_src_deg: float,
                   sigma_box_deg: float) -> float:
    """源被 mip 级读取足迹糊过之后的样子（高斯 ⊛ 盒 ≈ 高斯，方差相加；幅度按能量守恒缩）。"""
    s2 = sigma_src_deg * sigma_src_deg
    p2 = s2 + sigma_box_deg * sigma_box_deg
    if p2 <= 0.0:
        return source(theta_deg, bg, amp, sigma_src_deg)
    return bg + amp * (s2 / p2) * math.exp(-(theta_deg * theta_deg) / (2.0 * p2))


# ── 预测剖面 ─────────────────────────────────────────────────────────────────
def profile_at(gamma_n_deg: float, roughness: float, level: int, face_size: int,
               mip_levels: int, bg: float, amp: float, sigma_src_deg: float,
               delta_lod: float = 0.0, n_gam: int = 220, n_psi: int = 96,
               no_lod: bool = False) -> float:
    """输出方向 N（与太阳夹 γ_N）处的期望值：对 N 的半球做 2D 求积。

    L 由 (γ, ψ) 参数化（γ = ∠(L,N)，ψ = 绕 N 的方位）；θ(L,S) 由球面余弦定理给出。
    """
    gn = math.radians(gamma_n_deg)
    total = 0.0
    d_gam = (math.pi / 2.0) / n_gam
    d_psi = (2.0 * math.pi) / n_psi
    for i in range(n_gam):
        g = (i + 0.5) * d_gam
        cos_g = math.cos(g)
        sin_g = math.sin(g)
        dens = pdf_l(cos_g, roughness) * cos_g  # p_L · (N·L)
        if dens <= 0.0:
            continue
        m = abs_mip_of_sample(cos_g, roughness, level, face_size, mip_levels, delta_lod, no_lod)
        sb = 0.0 if no_lod else box_sigma_deg(m, face_size)
        # θ(L,S)：cos θ = cos γ_N cos γ + sin γ_N sin γ cos ψ
        a = math.cos(gn) * cos_g
        b = math.sin(gn) * sin_g
        acc = 0.0
        for j in range(n_psi):
            psi = (j + 0.5) * d_psi
            ct = a + b * math.cos(psi)
            theta = math.degrees(math.acos(max(-1.0, min(1.0, ct))))
            acc += source_blurred(theta, bg, amp, sigma_src_deg, sb)
        total += dens * acc * d_psi * sin_g * d_gam
    return total


def main() -> int:
    ap = argparse.ArgumentParser(description="债-145 判据闭式参考模型（角剖面板）")
    ap.add_argument("--w", type=int, default=256, help="源 cube mip0 面边长")
    ap.add_argument("--levels", default="3,5,7", help="逗号分隔的 mip level")
    ap.add_argument("--mip-levels", type=int, default=0, help="总级数（0 = log2(W)+1）")
    ap.add_argument("--delta", type=float, default=1.83, help="对照用的 LOD 整体偏移级数")
    ap.add_argument("--sigma-src", type=float, default=2.0, help="合成太阳高斯 σ（度）")
    ap.add_argument("--bg", type=float, default=1.0)
    ap.add_argument("--amp", type=float, default=1000.0)
    ap.add_argument("--gammas", default="0,2,4,6,9,12,16,20,26,34", help="剖面采样角（度）")
    a = ap.parse_args()
    ml = a.mip_levels or (int(math.log2(a.w)) + 1)

    print("模型自检：GGX 归一化 ∫D·cosθ·dω（应 = 1）")
    for r in (0.1, 0.45, 0.9):
        print(f"  roughness={r:>4}  →  {check_normalization(r):.6f}")

    gammas = [float(s) for s in a.gammas.split(",")]
    print(f"\nW={a.w} L={ml} N_s={SAMPLE_COUNT} 源σ={a.sigma_src}° bg={a.bg} amp={a.amp} "
          f"偏移={a.delta} 级")
    for lv in [int(s) for s in a.levels.split(",")]:
        rough = lv / float(ml - 1)
        print(f"\n=== level {lv}  (roughness {rough:.3f}) ===")
        print(f"{'γ(°)':>6} {'正确态':>12} {'偏+1.83':>12} {'比值':>7} "
              f"{'理想(无LOD)':>12} {'对/理想':>9} {'偏/理想':>9}")
        for g in gammas:
            ok = profile_at(g, rough, lv, a.w, ml, a.bg, a.amp, a.sigma_src, 0.0)
            bad = profile_at(g, rough, lv, a.w, ml, a.bg, a.amp, a.sigma_src, a.delta)
            ideal = profile_at(g, rough, lv, a.w, ml, a.bg, a.amp, a.sigma_src, no_lod=True)
            print(f"{g:>6.1f} {ok:>12.4f} {bad:>12.4f} "
                  f"{(bad / ok if ok > 0 else float('nan')):>7.3f} {ideal:>12.4f} "
                  f"{(ok / ideal if ideal > 0 else float('nan')):>9.4f} "
                  f"{(bad / ideal if ideal > 0 else float('nan')):>9.4f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
