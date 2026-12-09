#!/usr/bin/env python3
"""E8: clamp-to-fast 统计、hitDist 归一化信息量、specular demod 的残留视角依赖。

审查对象:
  rtgi_denoise_shape.slang::nrdChanStatsClip (慢历史钳进快历史 3×3 的 μ±γσ, YCoCg 逐通道)
  rtgi_nrd_temporal.comp.slang  快历史帽 6 / 慢历史帽 12, γ=2 (出厂)
  rtgi_denoise_shape.slang::nrdNormHitDist (A=3,B=0.1,C=20, smc)
  restir_resolve.comp.slang  specularDemod = specularO / max(F0, 0.01)
"""
import numpy as np

rng = np.random.default_rng(11)
OUT = []


def p(s=""):
    OUT.append(s)
    print(s)


def ema_cap(x, N):
    A = 0.0
    C = 0.0
    out = []
    for v in x:
        A = min(A + 1, N)
        a = 1.0 / A
        C = a * v + (1 - a) * C
        out.append(C)
    return np.array(out)


p("=" * 78)
p("E8a  clamp-to-fast: 正确历史被误钳的概率与代价 (平坦面, iid 噪声)")
p("=" * 78)
T = 30000
SIG = 0.1
MU = 1.0
x = MU + rng.normal(0, SIG, T)
slow = ema_cap(x, 12)
fast = ema_cap(x, 6)
# 3×3 邻域: 平坦面上邻居是独立同分布的快历史(空间不相关情形)
nb = np.stack([ema_cap(MU + rng.normal(0, SIG, T), 6) for _ in range(8)])
BURN = 500
clamped = 0
bias = []
for t in range(BURN, T):
    vals = np.concatenate([[fast[t]], nb[:, t]])
    mu = vals.mean()
    sd = vals.std()  # 总体 std (÷9, 产品口径)
    lo, hi = mu - 2 * sd, mu + 2 * sd
    h = slow[t - 1]  # 上一帧慢历史(递推里混进来的那一份)
    hc = np.clip(h, lo, hi)
    if hc != h:
        clamped += 1
    bias.append(hc - h)
p(f"\n  静态平坦面: 慢历史被钳帧占比 = {clamped/(T-BURN)*100:.2f}%")
p(f"  钳位引入的平均偏移 = {np.mean(bias):+.5f} (≈0 = 无系统偏), |偏移|均值 = {np.mean(np.abs(bias)):.5f}")
p(f"  快历史残余 std = {np.std(fast[BURN:]):.5f} (理论 σ/√11 = {SIG/np.sqrt(11):.5f})")
p(f"  慢历史残余 std = {np.std(slow[BURN:]):.5f} (理论 σ/√23 = {SIG/np.sqrt(23):.5f})")
p("  ⟹ 静态下误钳率低(盒宽 2σ_f ≈ 0.6σ, 慢历史偏离 ~0.3σ), 机制近似无害;")
p("     但它也几乎不动 ⟹ 静态下 M2 的收益读不出是预期内的。")

# 阶跃: 钳位能否加速慢历史跟踪?
p("\n  0→1 阶跃 (t=500), 钳位 vs 不钳位的慢历史跟踪:")
xs = np.concatenate([np.zeros(500), np.ones(1500)])
sl = ema_cap(xs, 12)
fa = ema_cap(xs, 6)
nbs = np.stack([ema_cap(np.concatenate([np.zeros(500), np.ones(1500)]), 6) for _ in range(8)])
slc = sl.copy()
for t in range(501, 2000):
    vals = np.concatenate([[fa[t - 1]], nbs[:, t - 1]])
    mu, sd = vals.mean(), vals.std()
    slc[t] = np.clip(sl[t - 1], mu - 2 * sd, mu + 2 * sd)
    # 注意: 产品里钳的是'混进来前的历史', 这里近似为钳上一帧输出再递推
    slc[t] = (1 / 12) * xs[t] + (11 / 12) * slc[t]
t90a = 500 + np.argmax(sl[500:] >= 0.9)
t90b = 500 + np.argmax(slc[500:] >= 0.9)
p(f"  不钳位到 90%: +{t90a-500} 帧;  钳位到 90%: +{t90b-500} 帧")
p("  ⟹ 阶跃下快历史先动, 盒跟着动, 钳位把慢历史拽向快历史 ⟹ 跟踪加速(机制成立)。")
p("     但相机运动下快慢吃同一次重投影 ⟹ 一起滞后 ⟹ 盒分不出'滞后'与'运动'")
p("     (M2b 实测 lag 湿面+31%/门洞+73% 的机理, 与文档自述一致)。")

p("")
p("=" * 78)
p("E8b  hitDist 归一化的信息量 (自研尾不消费它; 外部 NRD 臂消费)")
p("=" * 78)
p("\n  h = saturate(t / ((3 + 0.1·z)·lerp(20, 1, smc))),  smc = (1-2^(-200r²))·√r")
for r, name in ((0.737, "干石(diffuse)"), (0.322, "湿面(spec)"), (0.051, "湿面镜面端")):
    smc = (1 - 2 ** (-200 * r * r)) * np.sqrt(r)
    L = 20 + (1 - 20) * smc
    p(f"\n  {name} r={r}: smc={smc:.3f}, lerp(20,1,smc)={L:.2f}")
    p("    z(m)   f=(3+0.1z)·L (m)   t=5m→h   t=20m→h   t=50m→h")
    for z in (5, 10, 30):
        f = (3 + 0.1 * z) * L
        hs = [min(1, t / f) for t in (5, 20, 50)]
        p(f"    {z:4.0f}     {f:7.2f}        {hs[0]:.3f}    {hs[1]:.3f}     {hs[2]:.3f}")
p("\n  ⟹ diffuse 干石: z=10 m 时 f≈14.8 m, Bistro 院内 GI 命中常 >15 m ⟹ h 大面积饱和 1,")
p("     归一化距离失去分辨力。RELAX 用 hitT 驱动空间核半径(lobe 尺度), 本链空间核")
p("     是固定 step 1/2(+copy), 不吃 hitDist ⟹ 'NRD 形状'的数据契约里有 hitDist,")
p("     但自研尾的滤波器没有任何物理尺度随它变 —— 结构缺口, 不是参数问题。")

p("")
p("=" * 78)
p("E8c  specularDemod = specularO/F0 的残留视角依赖 (Fresnel 未被除掉)")
p("=" * 78)
p("\n  NRD 契约: demod 后的信号应近似视角无关(乘回 envBRDF 即可)。本链只除 F0。")
p("  白炉(L=1)下 spec_demod(V,r) = ∫ GGX·(F/F0)·NoL dω, F/F0 = 1+(1/F0-1)(1-VoH)^5。")
p("  若 demod 完全, 该积分应与 V 无关(=方向反照率/F0 的常数); 量它随 NoV 的变化:")

th = np.linspace(0, np.pi / 2, 120)
ph = np.linspace(0, 2 * np.pi, 240, endpoint=False)
TH, PH = np.meshgrid(th, ph, indexing="ij")
dω = np.sin(TH) * (th[1] - th[0]) * (ph[1] - ph[0])
Ld = np.stack([np.sin(TH) * np.cos(PH), np.sin(TH) * np.sin(PH), np.cos(TH)], axis=-1)
NoL = np.cos(TH)
N = np.array([0, 0, 1.0])
F0 = 0.04


def spec_demod(NoV, r):
    V = np.array([np.sqrt(1 - NoV**2), 0, NoV])
    a = r * r; a2 = a * a
    H = V + Ld
    H = H / np.linalg.norm(H, axis=-1, keepdims=True)
    NoH = np.clip(np.einsum("...i,...i->...", N, H), 0, 1)
    VoH = np.clip(np.einsum("...i,...i->...", V, H), 0, 1)
    d = NoH**2 * (a2 - 1) + 1
    D = a2 / (np.pi * d * d + 1e-7 * a2)
    FoverF0 = 1 + (1 / F0 - 1) * (1 - VoH) ** 5
    k = a * 0.5
    G = (NoV / (NoV * (1 - k) + k)) * (NoL / (NoL * (1 - k) + k))
    brdf = D * G * FoverF0 / (4 * NoV * NoL + 1e-4) * NoL
    return np.sum(brdf * dω)


for r in (0.322, 0.737):
    vals = [(nov, spec_demod(nov, r)) for nov in (0.26, 0.5, 0.9)]
    base = vals[-1][1]
    s = ", ".join(f"NoV={nov:.2f}: {v/base:.2f}×" for nov, v in vals)
    p(f"  r={r}: 相对 NoV=0.9 的倍数  {s}")
p("\n  ⟹ 掠射(NoV=0.26)下 demod 后的 spec 信号仍比正视大数倍(Fresnel 增强未被除掉)。")
p("     它不是'小残留': 湿面掠射正是 Bistro 主视角。正确的 demod 因子是 envBRDF")
p("     (split-sum: F0·A(r,NoV)+B(r,NoV)), 不是常数 F0。文档承认'仍随 V 变'并用")
p("     判据③拒历史, 但 E5 已证判据③在纯 yaw 下拒不掉 ⟹ 两条防线同时失守。")

with open("review/nrd_math/out/e5.txt", "w") as f:
    f.write("\n".join(OUT) + "\n")
