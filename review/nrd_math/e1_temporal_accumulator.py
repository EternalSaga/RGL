#!/usr/bin/env python3
"""E1/E3: 时域累积器的闭式性质与数值验证。

审查对象: rgl/shaders/rtgi_nrd_temporal.comp.slang
  A_t = min(A_{t-1}+1, N);  alpha = 1/A_t;  C_t = alpha*c_t + (1-alpha)*C_{t-1}
代码注释声称: "历史里那 A 格每格权重 1/A, 与'等权平均 A 帧'逐位等价(不是 EMA 那种指数遗忘)"。
本脚本验证该声称在帽子饱和后是否成立, 并给出正确的稳态量:
  脉冲响应 / 平均滞后 / 方差缩减 / 阶跃响应 / 鬼影尾巴。
另验证 2026-11-19 噪点批的支撑折减 alphaEff = alpha*Σw 的方向与连续性。
"""
import numpy as np

rng = np.random.default_rng(20261120)
OUT = []


def p(s=""):
    OUT.append(s)
    print(s)


def run_accum(c, N, support=None):
    """逐帧跑产品递推。support=None 表示 Σw=1; 否则给逐帧 Σw 序列。"""
    A = 0.0
    C = 0.0
    out = []
    for t, x in enumerate(c):
        A = min(A + 1.0, N)
        alpha = 1.0 / A
        if support is not None:
            alpha *= support[t]
        C = alpha * x + (1.0 - alpha) * C
        out.append(C)
    return np.array(out)


def impulse_weights(N, T=400):
    """稳态权重 β_k = 当前输出里'k 帧前那一帧'的权重。
    系统是时变的(α_t=1/A_t), 爬坡段的脉冲响应≠稳态权重 ⟹ 脉冲必须放在饱和之后。
    饱和后 α 恒 1/N, 脉冲响应 β_k = (1/N)(1-1/N)^k, Σβ=1。"""
    c = np.zeros(T)
    c[100] = 1.0  # 100 > N, 已饱和
    w = run_accum(c, N)[100:]
    return w


p("=" * 78)
p("E1  帽限线性累积 vs 注释声称的'等权平均 A 帧'")
p("=" * 78)
for N in (6, 12, 32):
    w = impulse_weights(N)
    # 饱和后(t>=N)的解析权重: w_k = (1/N)(1-1/N)^k, k = 距当前帧的帧数
    k = np.arange(len(w))
    ana = np.where(k == 0, 1.0 / N, (1.0 / N) * (1 - 1.0 / N) ** k)
    # 注意 ramp 段前 N 帧是精确盒平均, 之后转 EMA; 比较 t>=2N 的尾部
    tail = slice(2 * N, None)
    err = np.max(np.abs(w[tail] - ana[tail]))
    mean_lag = np.sum(k * w) / np.sum(w)          # 权重的一阶矩 = 平均滞后(帧)
    var_red = np.sum(w**2)                        # iid 输入方差缩减 = Σw²
    box_lag = (N - 1) / 2.0
    box_var = 1.0 / N
    p(f"\nN={N}:")
    p(f"  饱和段脉冲响应与 EMA 解析式 (1/N)(1-1/N)^k 最大偏差 = {err:.3e}")
    p(f"  平均滞后      = {mean_lag:8.3f} 帧   (盒平均声称: {box_lag:.1f} 帧)")
    p(f"  iid 方差缩减  = {var_red:8.5f}        (盒平均声称: {box_var:.5f})")
    p(f"  等效噪声窗长  = {1/var_red:8.2f} 帧   (= (2-α)/α = 2N-1 = {2*N-1})")
    p(f"  阶跃到 90% 需 ~{N*np.log(10):.1f} 帧, 到 99% 需 ~{N*np.log(100):.1f} 帧"
      f"   (盒平均: {N} 帧内完全跟上)")
    p(f"  鬼影残尾 (1-1/N)^n: n=12: {(1-1/N)**12:.4f}, n=24: {(1-1/N)**24:.4f},"
      f" n=48: {(1-1/N)**48:.4f}")

# 直接数值验证: iid 输入下稳态方差
p("\n数值验证 (iid N(0,1) 输入):")
for N in (6, 12):
    # 确定性方差递推 v_t = α²·1 + (1-α)²·v_{t-1} (iid ⟹ 交叉项 0), 迭代到收敛
    v = 0.0
    for _ in range(2000):
        a = 1.0 / N
        v = a * a + (1 - a) ** 2 * v
    c = rng.normal(0, 1, 200000)
    C = run_accum(c, N)
    vmc = np.var(C[1000:])
    p(f"  N={N}: 递推精确 Var = {v:.6f} | MC(2e5帧) = {vmc:.5f} | 理论 1/(2N-1) = {1/(2*N-1):.6f}"
      f" | 盒平均 1/N = {1/N:.5f}")

p("\n结论: 帽子饱和后递推是 α=1/N 的 EMA, 不是 N 帧盒平均。")
p("      '与等权平均 A 帧逐位等价'只在爬坡段(A<N)成立; 稳态(静态场景的运行点)不成立。")
p("      稳态平均滞后 = N-1 帧(盒平均的 2 倍), 等效噪声窗 = 2N-1 帧(盒平均的 ~2 倍)。")

p("")
p("=" * 78)
p("E3  支撑折减 alphaEff = alpha·Σw 的方向与连续性")
p("=" * 78)
p("\n产品式: accum = lerp(cur, hist, 1-alphaEff) = alphaEff·cur + (1-alphaEff)·hist")
p("⟹ alphaEff 是**本帧**权重; 历史权重 = 1-alphaEff。")
for N in (12,):
    p(f"\nN={N}, 持续部分支撑 Σw=s (稳态):")
    p("   s      α_eff=α·s    历史权重 1-α_eff    等效噪声窗 (2-α_eff)/α_eff")
    for s in (1.0, 0.75, 0.5, 0.25, 0.1, 0.01):
        a = s / N
        p(f"  {s:5.2f}    {a:9.5f}      {1-a:9.5f}          {(2-a)/a:9.1f} 帧")
    p("  s=0 (四格全拒): 走默认支 ⟹ 纯本帧, A=1 (历史权重 0)")
    p("  ⟹ s→0+ 时历史权重→1, 而 s=0 时历史权重=0: 在去遮挡边界上存在**跳变**。")

# 阶跃响应对比: 支撑折减让响应变慢还是变快?
p("\n阶跃响应 (c: 前 200 帧=0, 之后=1; 持续 Σw=s, N=12):")
c = np.concatenate([np.zeros(200), np.ones(400)])
for s in (1.0, 0.5, 0.25):
    C = run_accum(c, 12, support=np.full(len(c), s))
    t90 = 200 + np.argmax(C[200:] >= 0.9)
    t50 = 200 + np.argmax(C[200:] >= 0.5)
    p(f"  s={s:4.2f}: 到 50% 需 {t50-200:3d} 帧, 到 90% 需 {t90-200:3d} 帧")
p("  ⟹ Σw 越小响应越慢(历史权重越大)。注释'支撑不足时三条一起变保守/少信历史'")
p("     与式子的实际方向相反: 式子让部分支撑像素**更信历史**、记忆更长。")

# 它真正买到的东西: 接受率抖动下的时域方差
p("\n支撑折减的真实收益面: 判据逐帧抖动(Σw 在 0.25/1 间随机)时的输出方差:")
T = 200000
c = rng.normal(0, 1, T)
s_flick = rng.choice([0.25, 1.0], T)
for label, sup in (("无折减(α=1/A)", np.ones(T)), ("有折减(α·Σw)", s_flick)):
    C = run_accum(c, 12, support=sup)
    p(f"  {label}: Var = {np.var(C[1000:]):.5f}")
p("  (折减在 Σw 小的帧减小更新步长 ⟹ 抑制'接受率抖动'注入的噪声; 这是它可能净赚的机制,")
p("   但代价是同方向拉长的滞后, 且与'少信历史'的文字声称相反。)")

with open("review/nrd_math/out/e1.txt", "w") as f:
    f.write("\n".join(OUT) + "\n")
