#!/usr/bin/env python3
"""E4/E5/E6: 物理假设审查 —— BRDF 拆分、方差分摊、specular 视角依赖、边缘停止角宽度。

审查对象:
  restir_gi.slang::restirGiBrdfSplit (Lambert NdotL/π + GGX, 无 (1-F) 漫反射补偿)
  restir_resolve.comp.slang  var_路 = varO·(本路交付/O)²  (声称是精确换算)
  rtgi_nrd_temporal.comp.slang  spec 深度判据③ (跨帧同屏幕格视差检验)
  rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma (σ_eff = σ_n + r⁴) 与注释里的数值自检
材质参数 = Bistro 标定 (git:docs/denoise_shape_plan.md / rtgi_nrd_shape.slang):
  干石/木/墙 roughness = 0.737 (字节188), 湿面 0.051..0.349 (p50=0.322), F0=0.04。
"""
import numpy as np

rng = np.random.default_rng(2026)
OUT = []


def p(s=""):
    OUT.append(s)
    print(s)


PI = np.pi


def ggx_spec(N, V, L, r, F0):
    """逐字照 restirGiBrdfSplit: a=r², D=GGX, F=Schlick(VdotH), G=Smith(k=a/2), /4NoVNoL·NoL。"""
    NoL = np.dot(N, L)
    if NoL <= 0:
        return 0.0
    a = r * r
    a2 = a * a
    H = V + L
    H = H / np.linalg.norm(H)
    NoH = np.clip(np.dot(N, H), 0, 1)
    VoH = np.clip(np.dot(V, H), 0, 1)
    NoV = max(np.dot(N, V), 1e-4)
    d = NoH * NoH * (a2 - 1) + 1
    D = a2 / (PI * d * d + 1e-7 * a2)
    F = F0 + (1 - F0) * (1 - VoH) ** 5
    k = a * 0.5
    G = (NoV / (NoV * (1 - k) + k)) * (NoL / (NoL * (1 - k) + k))
    return D * G * F / (4 * NoV * NoL + 1e-4) * NoL


def env_radiance(dirs, sun_dir, sun_cos, L_sun=400.0, L_sky=1.0, blocker=None):
    """太阳盘 + 均匀天空; blocker = (center, cos半径, 透射率) 可选遮挡体。"""
    cos_sun = dirs @ sun_dir
    L = np.where(cos_sun > sun_cos, L_sun, L_sky)
    if blocker is not None:
        c, cr, tau = blocker
        L = np.where(dirs @ c > cr, L * tau, L)
    return L


def cosine_hemisphere(n, N):
    """余弦加权半球采样 (restir_init 的候选密度)。"""
    u1, u2 = rng.random(n), rng.random(n)
    r = np.sqrt(u1)
    phi = 2 * PI * u2
    x, y = r * np.cos(phi), r * np.sin(phi)
    z = np.sqrt(np.maximum(0, 1 - u1))
    # 局部坐标 -> 世界 (N 为 up 的简单情形直接用; 一般情形建基)
    N = np.asarray(N, float)
    up = np.array([0, 0, 1.0]) if abs(N[2]) < 0.99 else np.array([1.0, 0, 0])
    T = np.cross(up, N); T /= np.linalg.norm(T)
    B = np.cross(N, T)
    return x[:, None] * T + y[:, None] * B + z[:, None] * N


p("=" * 78)
p("E4  方差分摊公式 var_路 = varO·(本路交付/O)² 的精确性")
p("=" * 78)
p("\n公式成立的条件: O = a·D + S 中 D 与 S 成比例(完全相关)。一般情形")
p("Var(O) = a²Var(D) + Var(S) + 2a·Cov(D,S), 只有 Cov=D·S 比例项时才能写成 Var(O)·(D/O)²。")

N = np.array([0, 0, 1.0])
sun_el = np.deg2rad(45)
sun_dir = np.array([np.cos(sun_el), 0, np.sin(sun_el)])
sun_cos = np.cos(np.deg2rad(2.5))  # 太阳盘角半径 ~2.5° (Ω≈0.006 sr, 与文档 0.09% 半球同量级)
M = 400000
dirs = cosine_hemisphere(M, N)
NoL = dirs @ N
L_sun_env = env_radiance(dirs, sun_dir, sun_cos)
# 遮挡 regime: 半个半球被近墙挡住(透射 0.2) ⟹ 漫反射散布与镜面 lobe 解耦
blocker = (np.array([-0.7, 0.3, 0.6]), np.cos(np.deg2rad(55)), 0.2)
L_block_env = env_radiance(dirs, sun_dir, sun_cos, blocker=blocker)

D = (NoL / PI) * 1.0  # 每单位入射辐亮度的漫反射 demod 贡献


def report(mat_name, albedo, metallic, r, V, L_env):
    a = albedo * (1 - metallic)
    F0 = np.where(metallic > 0.5, albedo, 0.04)
    S = np.array([ggx_spec(N, V, d, r, float(F0)) for d in dirs[:20000]])
    Ls = L_env[:20000]
    Ds = D[:20000] * Ls
    Ss = S * Ls
    Os = a * Ds + Ss
    vD, vS, vO = np.var(Ds, ddof=1), np.var(Ss, ddof=1), np.var(Os, ddof=1)
    cov = np.cov(Ds, Ss, ddof=1)[0, 1]
    # 产品式: 用被选样本的比值; RIS 按亮度选 ⟹ 用亮度加权的比值近似
    w = Os / Os.sum()
    ratio = np.sum(w * (Ds / np.maximum(Os, 1e-9)))
    est = vO * ratio**2
    corr = cov / np.sqrt(vD * vS) if vD * vS > 0 else 0
    p(f"  {mat_name:14s} a={a:.2f} r={r:.3f}: Var(D)={vD:.3e} Var(S)={vS:.3e}"
      f" corr(D,S)={corr:+.3f}")
    p(f"                 产品估计 varD = varO·(D/O)² = {est:.3e}   估计/真值 = {est/vD:.3f}")


V45 = np.array([np.sin(np.deg2rad(45)), 0, np.cos(np.deg2rad(45))])
V75 = np.array([np.sin(np.deg2rad(75)), 0, np.cos(np.deg2rad(75))])
p("\nRegime A: 太阳+天空 (方差主要来自太阳盘 ⟹ D,S 同涨落, 高相关):")
report("干石", 0.5, 0.0, 0.737, V45, L_sun_env)
report("湿面(掠射)", 0.3, 0.0, 0.322, V75, L_sun_env)
report("金属", 0.9, 1.0, 0.35, V45, L_sun_env)
p("\nRegime B: 太阳+天空+近墙遮挡 (漫反射散布来自遮挡图案, 与镜面 lobe 部分解耦):")
report("干石", 0.5, 0.0, 0.737, V45, L_block_env)
report("湿面(掠射)", 0.3, 0.0, 0.322, V75, L_block_env)
p("\nRegime C: 湿面太阳反光对齐 (V 镜面方向准直太阳, 高光最强情形):")
Vg = np.array([-np.cos(np.deg2rad(45)), 0, np.sin(np.deg2rad(45))])
report("湿面反光", 0.3, 0.0, 0.322, Vg, L_sun_env)
report("干石反光", 0.5, 0.0, 0.737, Vg, L_sun_env)
p("\n⟹ 高相关时公式近似成立; 解耦时偏差可达数倍。且金属(a=0)时 diffuse 路交付恒 0,")
p("   但 O>0 ⟹ deliveredIsZero 不触发 ⟹ 给一条交付为 0 的路写入非零方差(白做但无害)。")

p("")
p("=" * 78)
p("E5  specular 的视角依赖 vs 深度判据③ (纯 yaw 旋转)")
p("=" * 78)
p("\n判据③: |prevZ − curZ(同屏幕格)| ≤ 0.1·max(curZ, eps)。纯相机 yaw 下远处地面")
p("同屏幕格的深度几乎不变 ⟹ 判据通过; 但 GGX 反射随 V 变。量每度 yaw 的反射变化:")

# 密集半球积分 R_spec(V) = ∫ GGX(N,V,L)·L_env(L)·NoL dω
th = np.linspace(0, np.pi / 2, 90)
ph = np.linspace(0, 2 * PI, 180, endpoint=False)
TH, PH = np.meshgrid(th, ph, indexing="ij")
dω = np.sin(TH) * (th[1] - th[0]) * (ph[1] - ph[0])
Ldirs = np.stack([np.sin(TH) * np.cos(PH), np.sin(TH) * np.sin(PH), np.cos(TH)], axis=-1)
NoL_g = np.cos(TH)
Lenv = env_radiance(Ldirs.reshape(-1, 3), sun_dir, sun_cos).reshape(TH.shape)


def R_spec(V, r):
    F0 = 0.04
    a = r * r; a2 = a * a
    H = V + Ldirs
    H = H / np.linalg.norm(H, axis=-1, keepdims=True)
    NoH = np.clip(np.einsum("...i,...i->...", N, H), 0, 1)
    VoH = np.clip(np.einsum("...i,...i->...", V, H), 0, 1)
    NoV = max(np.dot(N, V), 1e-4)
    d = NoH**2 * (a2 - 1) + 1
    D = a2 / (PI * d * d + 1e-7 * a2)
    F = F0 + (1 - F0) * (1 - VoH) ** 5
    k = a * 0.5
    G = (NoV / (NoV * (1 - k) + k)) * (NoL_g / (NoL_g * (1 - k) + k))
    brdf = D * G * F / (4 * NoV * NoL_g + 1e-4) * NoL_g
    return np.sum(brdf * Lenv * dω)


for r in (0.322, 0.737):
    p(f"\n  roughness={r} (α=r²={r*r:.3f}):")
    for el in (15, 45):
        # 太阳反光几何: 镜面反射方向对准太阳 ⟹ V 仰角=太阳仰角, V 方位=太阳方位+180°
        # (这是湿面上'真高光'的情形; 否则 lobe 只看均匀天空, yaw 不变是平凡结论)
        sun_el_deg = el
        sd = np.array([np.cos(np.deg2rad(sun_el_deg)), 0, np.sin(np.deg2rad(sun_el_deg))])
        sun_dir_save = sun_dir
        sun_dir = sd
        Lenv = env_radiance(Ldirs.reshape(-1, 3), sun_dir, sun_cos).reshape(TH.shape)
        base_az = 180.0
        changes = []
        for daz in (1, 2, 5):
            V0 = np.array([np.cos(np.deg2rad(el)) * np.cos(np.deg2rad(base_az)),
                           np.cos(np.deg2rad(el)) * np.sin(np.deg2rad(base_az)),
                           np.sin(np.deg2rad(el))])
            V1 = np.array([np.cos(np.deg2rad(el)) * np.cos(np.deg2rad(base_az + daz)),
                           np.cos(np.deg2rad(el)) * np.sin(np.deg2rad(base_az + daz)),
                           np.sin(np.deg2rad(el))])
            R0, R1 = R_spec(V0, r), R_spec(V1, r)
            changes.append((daz, abs(R1 - R0) / max(R0, 1e-9)))
        s = ", ".join(f"Δ{d}°: {c*100:6.1f}%" for d, c in changes)
        p(f"    仰角{el}°(镜面准直太阳): {s}")
        sun_dir = sun_dir_save
        Lenv = env_radiance(Ldirs.reshape(-1, 3), sun_dir, sun_cos).reshape(TH.shape)
p("\n  ⟹ 湿面窄 lobe 在掠射下每度 yaw 的镜面变化可达数十%, 而深度判据③在纯旋转下")
p("     几乎恒过(远处同屏幕格深度差 ≪10%) ⟹ 12 帧历史把旧视角的反射留在新视角上。")
p("     物理正确的判据应比较反射方向/半矢量的重叠(随 roughness 缩), 不是深度视差。")
p("     diffuse 路无此问题(Lambert demod 视角无关) —— 两路分判据的方向是对的,")
p("     但 spec 那条判据量错了物理量。")

p("")
p("=" * 78)
p("E6  法向边缘停止的角宽度 vs GGX lobe; 注释数值自检; YCoCg 正交性")
p("=" * 78)


def ggx_hwhm(r):
    """D(θh) 半高全宽的一半(半矢量角); 反射方向 lobe ≈ 2×θh。r=1 时 D 均匀, 无半高交点。"""
    a2 = r**4
    if a2 >= 1.0:
        return float("nan")
    denom = np.sqrt(2) * a2
    c2 = (1 - denom) / (1 - a2)
    if c2 <= 0 or c2 >= 1:
        return float("nan")
    return np.degrees(np.arccos(np.sqrt(c2)))


def normal_gate_width(sigma):
    """w(θ)=exp(-(1-cosθ)²/(2σ²)) = exp(-(θ/θw)⁴/2) ⟹ θw=(4σ²)^{1/4}=√(2σ) (超 Gaussian)。"""
    return np.degrees(np.sqrt(2 * sigma))


p("\n  roughness   GGX反射lobe HWHM   法向门θw(σ_n=0.05+r⁴)   r⁴项")
for r in (0.051, 0.322, 0.349, 0.737, 1.0):
    sig = 0.05 + r**4
    p(f"   {r:5.3f}      {2*ggx_hwhm(r):6.1f}°            {normal_gate_width(sig):6.1f}°"
      f"              {r**4:.4f}")
p("  ⟹ 湿面 r=0.322: r⁴=0.0105 几乎不动门宽(18.1°→19.9°), 而镜面 lobe ~±11°;")
p("     法向门比镜面 lobe 宽 ⟹ 跨高光边界的邻居在法向项上几乎不被拦。")
p("     湿面后置滤波(rtgi_wet_spec_filter)又**没有亮度项** ⟹ 高光只靠深度项拦,")
p("     而高光边界深度连续 ⟹ 高光被空间滤波抹开(与 P4a 实测 dcr 下降同向)。")

p("\n  注释数值自检 (rtgi_atrous_kernel.slang 的'三档自检'):")
nd = 0.65
old = np.exp(-(nd**2) / (2 * 0.05**2))
sig_new = 0.05 + 0.737**4
new = np.exp(-(nd**2) / (2 * sig_new**2))
p(f"   干石 nd=0.65 旧式: 注释写 exp(-42), 实算 exp({nd**2/(2*0.05**2):.1f}) = {old:.2e}")
p(f"   干石 nd=0.65 新式: 注释写 e^-2.4≈0.09, 实算指数 {nd**2/(2*sig_new**2):.3f},"
  f" w = {new:.4f}")
p("   (两处注释算术有误, 结论'邻居不再下溢'仍成立; 但'三档自检'的数不是算出来的)")

p("\n  YCoCg 正交性 (rtgi_nrd_shape.slang 声称 'Y 与 Co/Cg 近似正交'):")
Y = np.array([0.25, 0.5, 0.25]); Co = np.array([0.5, 0, -0.5]); Cg = np.array([-0.25, 0.5, -0.25])
for name, u, v in (("Y·Co", Y, Co), ("Y·Cg", Y, Cg), ("Co·Cg", Co, Cg)):
    c = np.dot(u, v) / (np.linalg.norm(u) * np.linalg.norm(v))
    p(f"   {name}: cos = {c:+.4f}  (夹角 {np.degrees(np.arccos(np.clip(c,-1,1))):.1f}°)")
p("   ⟹ Co 与 Y/Cg 正交, 但 Y 与 Cg 夹角 70.5° (cos=1/3), '近似正交'不成立;")
p("      逐通道 μ±γσ 盒在 RGB 域是斜平行六面体, 且 iid RGB 噪声下 Cov(Y,Cg)=σ²/8≠0。")

with open("review/nrd_math/out/e3.txt", "w") as f:
    f.write("\n".join(OUT) + "\n")
