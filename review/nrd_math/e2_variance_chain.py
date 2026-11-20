#!/usr/bin/env python3
"""E2: 方差链审查 —— 双重计数、σ_l 刻度、fp16 抵消地板、阶跃瞬态。

审查对象:
  restir_resolve.comp.slang  g_out3 = varO·share² (候选集方差, E[v]≈σ²)
  rtgi_nrd_temporal.comp.slang  m2Cur = cur² + var;  accum2 = lerp(m2Cur, hist2, 1-α)
  rtgi_atrous.comp.slang  varC = max(0, m2C - m1C²);  σ_l = K·sqrt(dot(varC,luma))·(1/√A) + eps
声称(à-trous 文件头): "sqrt(m2-m1²) 量到的是单样本散布 σ_s, m1 残余 ≈ σ_s/√A
(EMA 的等价窗长就是 A)"。本脚本逐项验证。
"""
import numpy as np

rng = np.random.default_rng(42)
OUT = []


def p(s=""):
    OUT.append(s)
    print(s)


N = 12          # slow_history 出厂
K = 4           # restir_init 候选数
SIG = 0.1       # 单样本噪声 std (demod 域, O≈1 量级)
MU = 1.0
T = 6000
BURN = 1000


def candidate_var(x, k=K):
    """restir_init: K 个候选的逐通道样本方差(1/(K-1)), 这里取标量代表亮度。"""
    c = x + rng.normal(0, SIG, k)
    return np.var(c, ddof=1)


def chain(with_recursion=False, fp16_m1=False, spatial_rho=None):
    """跑产品递推。with_recursion: 颜色历史先过一个空间滤波(2D 场)。"""
    A = 0.0
    if not with_recursion:
        C = MU
        M2 = MU * MU + SIG * SIG
        vars_, res2 = [], []
        for t in range(T):
            x = MU + rng.normal(0, SIG)
            v = candidate_var(x)
            A = min(A + 1, N)
            a = 1.0 / A
            m2cur = x * x + v
            M2 = a * m2cur + (1 - a) * M2
            C = a * x + (1 - a) * C
            if t >= BURN:
                m1 = np.float16(C) if fp16_m1 else C
                var = max(0.0, M2 - float(m1) ** 2)
                vars_.append(var)
                res2.append((C - MU) ** 2)
        return np.array(vars_), np.array(res2)
    # 2D 递归版: 64×64 平坦场, F = 归一化 5×5 盒(平坦面上双边权重≈常数的上界情形)
    W = 64
    C = np.full((W, W), MU)
    M2 = np.full((W, W), MU * MU + SIG * SIG)
    kern = np.ones((5, 5)) / 25.0
    from scipy.signal import convolve2d
    vars_, res2, raw_, neg_ = [], [], [], []
    for t in range(T // 4):
        x = MU + rng.normal(0, SIG, (W, W))
        v = np.var(x + rng.normal(0, SIG, (K, W, W)), axis=0, ddof=1)
        A = min(A + 1, N)
        a = 1.0 / A
        M2 = a * (x * x + v) + (1 - a) * M2
        hist = convolve2d(C, kern, mode="same", boundary="symm")
        C = a * x + (1 - a) * hist
        if t >= BURN // 4:
            raw = M2 - C * C
            var = np.maximum(0.0, raw)
            vars_.append(var.mean())
            raw_.append(raw.mean())
            neg_.append((raw < 0).mean())
            res2.append(((C - MU) ** 2).mean())
    p(f"  [2D 递归诊断] 逐点 raw=m2-m1²: E[raw] = {np.mean(raw_):.5f} (= {np.mean(raw_)/SIG**2:.3f}σ²)")
    p(f"  [2D 递归诊断] raw<0 份额 = {np.mean(neg_)*100:.1f}% ⟹ max(0,·) 把散布整流成正偏:")
    p(f"  [2D 递归诊断] E[max(0,raw)] = {np.mean(vars_):.5f} (= {np.mean(vars_)/SIG**2:.3f}σ²),"
      f" 比 E[raw] 高 {(np.mean(vars_)/np.mean(raw_)-1)*100:.0f}%")
    return np.array(vars_), np.array(res2)


p("=" * 78)
p("E2a  方差双重计数: E[m2 - m1²] 对比单样本方差 σ²")
p("=" * 78)
p(f"\n参数: μ={MU}, σ={SIG}, K={K} 候选, 帽 N={N}, {T} 帧 (丢弃前 {BURN})")
v_arr, r_arr = chain()
Ev = v_arr.mean()
resid = np.sqrt(r_arr.mean())
p(f"  E[var] = {Ev:.6f}   σ² = {SIG**2:.6f}   E[var]/σ² = {Ev/SIG**2:.4f}")
p(f"  理论(无递归): 2 - α/(2-α) = 2 - 1/{2*N-1} = {2 - 1/(2*N-1):.4f}")
p(f"  颜色残余 std(C) = {resid:.6f}   理论 σ/√(2N-1) = {SIG/np.sqrt(2*N-1):.6f}")
p(f"  ⟹ m2 递推里既有 x_t² 的时域散布(≈σ²)又每帧注入候选方差 v(≈σ²): 同一份采样噪声计了两次。")

p("\nσ_l 刻度核对 (à-trous: σ_l = sqrt(var)·(1/√A), A=12):")
sig_l = np.sqrt(Ev) / np.sqrt(N)
p(f"  sqrt(E[var]) = {np.sqrt(Ev):.5f}  (≈√2·σ = {np.sqrt(2)*SIG:.5f})")
p(f"  产品 σ_l = {sig_l:.5f}")
p(f"  输入图真实残余 = {resid:.5f}")
p(f"  σ_l / 残余 = {sig_l/resid:.3f}   (注释声称的刻度 1/√A 隐含比值 1.0)")
p(f"  闭式: √2·√((2N-1)/N) = {np.sqrt(2*(2*N-1)/N):.3f}")
p(f"  若按'匹配残余'的正确刻度应为 1/√(2N-1) = {1/np.sqrt(2*N-1):.4f} (作用在 σ 上),")
p(f"  即对 sqrt(var)≈√2σ 应乘 {1/np.sqrt(2*(2*N-1)):.4f}, 而不是 1/√N = {1/np.sqrt(N):.4f}。")

p("\n历史对照 (旧全局 K=0.25 与 K=1 时代, α=0.1 EMA, 同样双重计数):")
res_old = SIG * np.sqrt(0.1 / 1.9)
p(f"  残余 = σ·√(α/(2-α)) = {res_old:.5f};  sqrt(E[var]) ≈ √2σ = {np.sqrt(2)*SIG:.5f}")
p(f"  K=1:   σ_l/残余 = {np.sqrt(2)*SIG/res_old:.2f}  (文档'~4倍'只数了 EMA 那半, 没数双重计数)")
p(f"  K=0.25: σ_l/残余 = {0.25*np.sqrt(2)*SIG/res_old:.2f}")

p("\nM1 递归(颜色历史先过 5×5 空间滤波)的敏感性:")
v2, r2 = chain(with_recursion=True)
p(f"  E[var]/σ² = {v2.mean()/SIG**2:.4f}   残余 std = {np.sqrt(r2.mean()):.6f}"
  f"   σ_l/残余 = {np.sqrt(v2.mean())/np.sqrt(N)/np.sqrt(r2.mean()):.3f}")
p("  ⟹ 递归之后 m1(=accum, 滤过)与 m2(=accum2, 未滤)不再是同一过程的矩:")
p("     逐点 m2-m1² 的散布 ≫ 均值, max(0,·) 整流出系统性正偏, 且 ~三成像素 var=0")
p("     ⟹ σ_l=eps ⟹ 那些像素 à-trous 几乎不混(_resolve 文件头'火点病'的同族, 由递归引入)。")
p("     SVGF 的 m1/m2 都是**未滤输入流**的矩; 本链把'递归颜色'当成了 m1。")

p("")
p("=" * 78)
p("E2b  fp16 抵消地板: var = m2(fp32) - m1(fp16)²")
p("=" * 78)
for sig in (0.1, 0.03, 0.01):
    SIG = sig
    va, ra = chain(fp16_m1=True)
    frac0 = np.mean(va <= 0)
    floor = np.sqrt(np.mean(va))
    p(f"  σ={sig:5.3f}: E[var] = {va.mean():.3e} | var≤0 被 clamp 份额 = {frac0*100:5.1f}%"
      f" | sqrt(E[var]) = {floor:.3e} | fp16 地板量级 2·μ²·2⁻¹¹ ≈ {2*MU**2*2**-11:.3e}")
SIG = 0.1
p("  ⟹ σ≳0.03 时双重计数项(≈2σ²)远大于 fp16 地板, 抵消不是主误差;")
p("     σ≲0.01 的收敛像素上地板与真方差同量级 —— 与 A1 验尸报告同族, 但今天只伤边缘停止权重。")

p("")
p("=" * 78)
p("E2c  阶跃瞬态: var = m2 - m1² 在信号跳变时的膨胀")
p("=" * 78)
A = 0.0
C = 0.0
M2 = 0.0
L = 1.0
peak = 0.0
peak_t = 0
tr = []
for t in range(200):
    x = 0.0 if t < 50 else L
    A = min(A + 1, N)
    a = 1.0 / A
    M2 = a * x * x + (1 - a) * M2
    C = a * x + (1 - a) * C
    var = max(0.0, M2 - C * C)
    if t >= 50:
        tr.append((t - 50, var))
        if var > peak:
            peak, peak_t = var, t - 50
p(f"  0→L 阶跃后 var 峰值 = {peak:.4f}·L² (t=+{peak_t} 帧), 理论峰 ≈ L²/4 = 0.25")
p(f"  瞬态 σ_l = sqrt(var)/√A 峰值 ≈ {np.sqrt(peak)/np.sqrt(N):.3f}·L —— 远大于稳态噪声尺度,")
p("  à-trous 在跳变后 ~2N 帧内对边缘几乎不设防(SVGF 同族弱点, 本链无方差上限/钳制)。")

with open("review/nrd_math/out/e2.txt", "w") as f:
    f.write("\n".join(OUT) + "\n")
