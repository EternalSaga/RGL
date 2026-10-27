#!/usr/bin/env python3
"""债-145 判据的闭式参考模型：env 预滤波亮斑的角宽该是多少（stdlib-only）。

**为什么存在**：`env_prefilter.comp.slang` 的逐样本 LOD 此前漏乘 4π（债-144，活了七天，
判据全绿）。事后立的债-145 要一条「能抓 LOD 标度错」的判据，而它不能是「把 shader 的式子在
CPU 再抄一遍」——债-138 那轮 CPU 同口径验证正是这么漏掉 4π 的（两侧常数不一致结构上验不出）。
本模型把亮斑拆成三个**各自有独立出处**的方差项，任何一项错了都能被归因到那一项：

    σ_tot² = σ_src² + σ_lobe² + σ_box²

* `σ_src`  = 测试源的构造常数（合成 env 里那颗"太阳"的高斯 σ，由生成脚本写死，不是量出来的）。
* `σ_lobe` = GGX 叶的半高角换算成高斯 σ。出处 = Heitz 2014 归一化式
             `D = α²/(π·(cos²θ·(α²−1)+1)²)`，α = roughness²；半高解 `cos²θ = (1−α²√2)/(1−α²)`
             是本文件自行求解的，**不读 shader**（shader 里根本没有这条——它只采样，不描述叶宽）。
* `σ_box`  = 逐样本 LOD 的读取足迹。出处 = 一句几何事实：在 mip 级 m 上双线性读一张盒式降采样
             金字塔，等效于对 2^m×2^m 个 mip0 纹素做平均；cube 面跨 90°、mip0 面边长 W
             ⟹ 一个 mip0 纹素 ≈ 90/W 度；盒滤波方差 = 宽度²/12。
             🔴 这一项**就是被测对象**，所以它必须来自"物理定义"而不是代码：
             `m = srcBase + lod_view`，`srcBase = level+1`（源视图看不到被写的那一级）。

**判据形态**（对 shader 实测图求量，与本模型的预测对拍）：常值背景可被预滤波**逐位**保持
（均匀不动点），于是 `out − 常值` 就是纯亮斑；对它求能量加权角二阶矩 `⟨θ²⟩`，
`σ_meas = sqrt(⟨θ²⟩/2)`（2D 高斯 ⟨θ²⟩ = 2σ²）。该量有界、不需要基线图像、对 LOD 标度单调。

**可行性读数**（`--report` 复现）：LOD 整体偏 +1.83 级（= 债-144 案发态）时，
level 7 的锥内能量占比 0.412 → 0.160、level 8 的 σ 比 2.10× ⟹ 判据有力。
level 10 两种形态**完全相同**（被 `srcBase = level+1` 的视图地板整个吃掉）——那不是判据失效，
那是债-145 的 ② 半边（机制面），本模型把它读成"σ比 = 1.00"如实报出。

用法：`python3 tools/env_lod_model.py [--w 2048] [--levels 1,3,5,7,8,9,10] [--delta 1.83]`
"""

from __future__ import annotations

import argparse
import math

# ── 出厂 env 的口径（san_giuseppe_bridge_4k 重投影面边长 / 级数 / 样本数）────────────
# ⚠ 这三个数**不是判据的期望值**，只是默认工作点；判据跑在自己的小合成 env 上时由调用方覆写。
DEFAULT_FACE_SIZE = 2048
DEFAULT_MIP_LEVELS = 12
SAMPLE_COUNT = 256  # env_prefilter.comp.slang::SAMPLE_COUNT


def texel_deg(face_size: int) -> float:
    """cube 面中心附近一个 mip0 纹素的角宽（度）。一个面跨 90°。"""
    return 90.0 / float(face_size)


def sa_texel(face_size: int) -> float:
    """一个源纹素覆盖的立体角（sr）：立方图 6 面各 W² 纹素铺满 4π 球面。"""
    return 4.0 * math.pi / (6.0 * face_size * face_size)


def ggx_half_angle_deg(roughness: float) -> float:
    """GGX 叶 D(θ) 降到峰值一半时的 θ（度）。

    D = α²/(π·d²)，d = cos²θ·(α²−1)+1，α² = roughness⁴。峰值在 cosθ=1：d = α²。
    半高：d = α²·√2 ⟹ cos²θ = (1 − α²√2)/(1 − α²)。
    """
    a2 = roughness**4
    if a2 >= 1.0:
        return 90.0
    c2 = (1.0 - a2 * math.sqrt(2.0)) / (1.0 - a2)
    c2 = max(0.0, min(1.0, c2))
    return math.degrees(math.acos(math.sqrt(c2)))


def lobe_sigma_deg(roughness: float) -> float:
    """半高全宽 → 高斯 σ：FWHM = 2√(2 ln2)·σ。"""
    return ggx_half_angle_deg(roughness) / (2.0 * math.sqrt(2.0 * math.log(2.0)))


def view_base(level: int) -> int:
    """源视图起始 mip（结构性防自引用：看不到正在写的那一级）。

    ⚠ 末两级（level = mipLevels−2 / −1）走特殊视图，本模型按一般式给读数；
    判据取样的 level 避开末两级，理由见模块头。
    """
    return level + 1


def peak_sample_pdf(roughness: float) -> float:
    """峰值 pdf 样本（θ_H = 0）的 pdf_L = D/4（V=N 时 H→L 的 Jacobian 是 1/4）。"""
    a2 = roughness**4
    d_peak = a2  # cos²θ = 1 ⟹ d = (α²−1)+1 = α²
    d_val = a2 / (math.pi * d_peak * d_peak)
    return max(d_val * 0.25, 1e-20)


def lod_view(level: int, roughness: float, face_size: int, mip_levels: int) -> float:
    """峰值 pdf 样本在**视图内**的 LOD（= 亮斑中心由最锐那批样本决定，故取下界）。

    口径 = 物理定义：一个样本覆盖 saSample = 1/(N·pdf)，源在 mip 级 m 的一个纹素覆盖
    saTexel·4^m，两者相等的那一级就是该读的那一级。
    """
    sa_sample = 1.0 / (SAMPLE_COUNT * peak_sample_pdf(roughness))
    base = view_base(level)
    src_max_lod = float(mip_levels - base) - 1.0
    raw = 0.5 * math.log2(sa_sample / sa_texel(face_size)) - float(base)
    return max(0.0, min(src_max_lod, raw))


def box_sigma_deg(abs_mip: float, face_size: int) -> float:
    """在绝对 mip 级 abs_mip 上读的等效高斯 σ（度）：盒宽 / √12。"""
    box = (2.0**abs_mip) * texel_deg(face_size)
    return box / math.sqrt(12.0)


def predict_sigma_tot(
    level: int,
    sigma_src_deg: float,
    face_size: int = DEFAULT_FACE_SIZE,
    mip_levels: int = DEFAULT_MIP_LEVELS,
    delta_lod: float = 0.0,
) -> dict:
    """一个 level 的预测：σ_tot = √(σ_src² + σ_lobe² + σ_box²)，并附各项分解与 LOD 读数。"""
    rough = level / float(mip_levels - 1)
    s_lobe = lobe_sigma_deg(max(rough, 1e-4))
    base = view_base(level)
    lod = lod_view(level, rough, face_size, mip_levels) + delta_lod
    src_max_lod = float(mip_levels - base) - 1.0
    lod = max(0.0, min(src_max_lod, lod))
    s_box = box_sigma_deg(base + lod, face_size)
    s_tot = math.sqrt(sigma_src_deg**2 + s_lobe**2 + s_box**2)
    return dict(
        level=level,
        roughness=rough,
        sigma_src=sigma_src_deg,
        sigma_lobe=s_lobe,
        lod_view=lod,
        abs_mip=base + lod,
        sigma_box=s_box,
        sigma_tot=s_tot,
    )


def concentration_in_cone(sigma_tot_deg: float, theta_ref_deg: float) -> float:
    """2D 高斯落在 θ_ref 锥内的能量占比：有界 [0,1]，与幅度/总能量无关。"""
    return 1.0 - math.exp(-(theta_ref_deg**2) / (2.0 * sigma_tot_deg**2))


def main() -> int:
    ap = argparse.ArgumentParser(description="债-145 判据闭式参考模型")
    ap.add_argument("--w", type=int, default=DEFAULT_FACE_SIZE, help="mip0 面边长")
    ap.add_argument("--levels", default="1,3,5,7,8,9,10", help="逗号分隔的 mip level")
    ap.add_argument("--delta", type=float, default=1.83, help="对照用的 LOD 整体偏移级数")
    ap.add_argument("--sigma-src", type=float, default=1.5, help="合成太阳的高斯 σ（度）")
    ap.add_argument("--cone", type=float, default=8.0, help="锥内占比的参考角（度）")
    a = ap.parse_args()

    levels = [int(s) for s in a.levels.split(",") if s.strip()]
    print(
        f"W={a.w} L={DEFAULT_MIP_LEVELS} N={SAMPLE_COUNT} 源太阳 σ={a.sigma_src}° "
        f"锥={a.cone}°  偏移={a.delta} 级"
    )
    print(
        f"{'lv':>3} {'rough':>6} {'叶σ':>7} {'LOD':>5} {'绝对mip':>7} {'盒σ':>7} "
        f"{'σ_tot对':>8} {'C对':>6} | {'σ_tot偏':>8} {'C偏':>6} {'σ比':>5} {'ΔC':>7}"
    )
    for lv in levels:
        ok = predict_sigma_tot(lv, a.sigma_src, a.w, DEFAULT_MIP_LEVELS, 0.0)
        bad = predict_sigma_tot(lv, a.sigma_src, a.w, DEFAULT_MIP_LEVELS, a.delta)
        c_ok = concentration_in_cone(ok["sigma_tot"], a.cone)
        c_bad = concentration_in_cone(bad["sigma_tot"], a.cone)
        print(
            f"{lv:>3} {ok['roughness']:>6.3f} {ok['sigma_lobe']:>7.2f} {ok['lod_view']:>5.2f} "
            f"{ok['abs_mip']:>7.2f} {ok['sigma_box']:>7.2f} {ok['sigma_tot']:>8.2f} {c_ok:>6.3f} | "
            f"{bad['sigma_tot']:>8.2f} {c_bad:>6.3f} {bad['sigma_tot']/ok['sigma_tot']:>5.2f} "
            f"{c_bad - c_ok:>+7.3f}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
