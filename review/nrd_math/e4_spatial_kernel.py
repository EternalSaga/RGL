#!/usr/bin/env python3
"""E7: 空间侧审查 —— 上采样奇偶噪声传递、掠射地面深度门、à-trous 深度门作用距离。

审查对象:
  rtgi_upsample.comp.slang  q = p/D, 样本在整数 i (块左上口径), tent×深度×法向
  rtgi_atrous_kernel.slang  kSigmaDepth=0.001 (非线性深度域绝对阈值)
  rtgi_upsample.comp.slang  kSigmaRelDepth=0.02 (世界距离相对差, 1/(1-d) 代理)
投影参数 = Bistro 实际 (kdx/frame/ecs/ecs_impl.cppm): 标准 Z, near≈5 m, far=dist+半径≈246 m。
"""
import numpy as np

rng = np.random.default_rng(7)
OUT = []


def p(s=""):
    OUT.append(s)
    print(s)


p("=" * 78)
p("E7a  上采样的奇偶噪声传递 (样本在块左上 ⟹ 重建核不是平移不变的)")
p("=" * 78)
p("\nq=p/D (D=2), 样本位置=整数 i。偶像素 p=2i 恰落样本上(tent 权 1), 奇像素落两样本中间。")
p("平坦面(深度/法向门≈1)上, 四类奇偶的 tent 权重与 iid 噪声方差传递:")
p("  (even,even): 1 tap×1      ⟹ Var 传递 1")
p("  (odd, even): 2 tap×0.5    ⟹ Var 传递 0.5")
p("  (even,odd ): 2 tap×0.5    ⟹ Var 传递 0.5")
p("  (odd, odd ): 4 tap×0.25   ⟹ Var 传递 0.25")

# 数值验证: 半分辨率 iid 噪声场, 按产品式重建
W, H = 256, 256
half = rng.normal(0, 1, (H // 2, W // 2))
full = np.zeros((H, W))
for py in range(H):
    for px in range(W):
        q = np.array([px, py]) / 2.0
        i0 = np.floor(q).astype(int)
        s = 0.0
        for oy in range(2):
            for ox in range(2):
                i = i0 + [ox, oy]
                if i[0] >= W // 2 or i[1] >= H // 2:
                    continue
                dxy = q - i
                wt = max(0, 1 - abs(dxy[0])) * max(0, 1 - abs(dxy[1]))
                s += wt * half[i[1], i[0]]
        full[py, px] = s
p("\n数值验证 (256×256 iid 半分辨率噪声, 产品 tent 重建):")
for cy in range(2):
    for cx in range(2):
        v = np.var(full[cy::2, cx::2])
        p(f"  parity({cx},{cy}): Var = {v:.4f}")
p("  ⟹ 交付面噪声被奇偶调制: 偶偶像素带满噪声, 奇奇像素只有 1/4。")
p("     这是'样本在块左上'口径的固有后果(不是 bug): 重建核随像素奇偶变化,")
p("     等效于给交付图叠了一层固定的棋盘增益。NRD 用 SH resolve / 块中心重建避免它。")
p("     à-trous 先把噪声空间相关化, 调制深度会减轻, 但偶偶像素'零重建滤波'仍在。")

p("")
p("=" * 78)
p("E7b  掠射地面: 上采样世界距离门 (σ_rel=2%) 何时开始拒同面邻居")
p("=" * 78)
p("\n相机高 h=5 m (Bistro 相机 4–6 m), fov 45°, 1080 行 ⟹ 每像素角 δ=0.0417°。")
p("地面点水平距 x: 视深 z=h/sinφ, x=h/tanφ; 每像素 Δz/z = δ·x/h (沿地面)。")
h = 5.0
delta = np.deg2rad(45 / 1080)
p("   x(m)   每全像素Δz/z   半分辨率邻居(≈1全像素)rel   上采样权重 exp(-rel²/2σ²)")
for x in (5, 10, 20, 30, 50, 80):
    rel_per_pix = delta * x / h
    rel = rel_per_pix * 1.0  # 查询像素与样本点最多差 1 全像素(奇像素 0.5 texel=1 pixel)
    w = np.exp(-rel**2 / (2 * 0.02**2))
    p(f"   {x:5.0f}    {rel_per_pix*100:7.3f}%        {rel*100:7.3f}%            {w:.4f}")
p("  ⟹ x≳50 m 后同面邻居权重开始系统性打折(80 m 处 w≈0.84)。上采样查询与样本")
p("     最多差 1 全像素, 所以这条衰减是温和的; 但方向与 P4a 第 1 档 mid/far dcr")
p("     掉 43–48% 一致: 远景的问题不是滤波不够, 是重建/滤波核被几何门掐死,")
p("     加空间滤波半径治不了它(湿核 step 8 的跨度 16 全像素, 同一门掐得更狠)。")

p("")
p("=" * 78)
p("E7c  à-trous 深度门 (σ_d=0.001, 非线性深度域) 的作用距离")
p("=" * 78)
p("\n标准 Z: d(z) = f/(f-n)·(1-n/z), n=5 m, f=246 m (Bistro)。")
n, f = 5.0, 246.0


def depth(z):
    return f / (f - n) * (1 - n / z)


p("   z(m)   Δz=0.1m→Δd    w(Δd)     Δz=0.5m→Δd    w(Δd)     Δz=1m→Δd     w(Δd)")
for z in (10, 20, 30, 50, 80, 120):
    row = f"   {z:5.0f}"
    for dz in (0.1, 0.5, 1.0):
        dd = depth(z + dz) - depth(z)
        w = np.exp(-dd**2 / (2 * 0.001**2))
        row += f"   {dd:9.2e}  {w:7.4f}"
    p(row)
# 10cm 台阶权重降到 0.5 的距离
from scipy.optimize import brentq
z_half = brentq(lambda z: np.exp(-(depth(z + 0.1) - depth(z))**2 / (2e-6)) - 0.5, 6, 200)
p(f"\n  10 cm 深度台阶的权重降到 0.5 的距离 ≈ {z_half:.1f} m; 更远处台阶'漏光'。")
p("  ⟹ σ_d=0.001 在 near=5 m 的标准 Z 下: 10 cm 台阶只在 ~21 m 内被有效拦,")
p("     1 m 台阶到 ~65 m 才拦得住。文档承认的'远景漏光'可闭式定量。")
p("     上采样已用 1/(1-d) 世界距离代理修好, à-trous/湿核没有 ——")
p("     同一链上两种深度口径, 远处 à-trous 混得过宽而 upsample 拒得过严, 方向相反。")

p("")
p("=" * 78)
p("E7d  à-trous 亮度门在平坦噪声面上的有效抽头数 (σ_l≈0.4σ 时)")
p("=" * 78)
p("\ndl = luma(邻居)-luma(中心) ~ N(0, 2σ²) (iid 噪声), w_l = exp(-dl²/(2σ_l²))。")
p("E[w_l] = σ_l/√(σ_l²+2σ²);  E[w_l²] = σ_l/√(σ_l²+4σ²) (高斯积分闭式)。")
for ratio in (0.4, 1.0, 2.0):
    s = ratio  # σ_l = ratio·σ
    Ew = s / np.sqrt(s**2 + 2)
    Ew2 = s / np.sqrt(s**2 + 4)
    sumW = 1 + 24 * Ew
    sumW2 = 1 + 24 * Ew2
    red = sumW2 / sumW**2
    p(f"  σ_l={ratio:.1f}σ: E[w]={Ew:.3f}, Σw={sumW:.2f}, 方差缩减 Σw²/(Σw)²={red:.4f}"
      f"  (等效抽头 {1/red:.1f}/25)")
p("  ⟹ 双重计数+1/√A 把 σ_l 推到 ~0.4σ (E2), 亮度门已经把 25 抽头削到 ~7.5 等效;")
p("     'σ_l 偏大 ⟹ 更敢混' 的收益被指数权重饱和吃掉, 代价(跨边混)却照付。")

with open("review/nrd_math/out/e4.txt", "w") as f:
    f.write("\n".join(OUT) + "\n")
