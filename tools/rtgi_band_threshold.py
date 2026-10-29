#!/usr/bin/env python3
"""债-175 验收线量具：三带增益 → (辐照度域相对误差 k, 画面变化) 对照表（stdlib-only）。

## 它量什么（一句话）

**「出射漫反射辐照度差百分之几，画面开始可辨」**——GT 主判据 L1（已换到辐照度域，
`docs/rtgi_gt_参考路径追踪.md` §0/§3）唯一能定的那条验收线（债-175）。本工具**只报数**，
产出一张 `k → 图像变化` 的曲线表；**最终那条线由主 agent 拿这张表连同读数交给 owner 拍**。

🔴 **本工具不写死任何可见性阈值**，也不许被改造成"红/绿"。理由不是谦虚，是本项目登记过的
两条反模式（`imgqa refuse` 原地可读）：阈值一旦写死就不许为了让它绿回头改它，而**带阈值的
相似度会被谈到通过为止**。红线比对算子恒为「逐位相同」，这里没有第二个算子。

## 为什么是"逐带"而不是全局强度

验收线要取**最敏感那种误差形状**的阈值——线定高了会放过可见误差。全局强度只覆盖 DC（l=0）
一种形状，而实测的表示误差住在**高阶**（①i：同一个型系数域 46.87% → 辐照度域 13.31%，
差额正是余弦卷积把 l=2 阻尼到 0.25 抹掉的）。⟹ 分别缩放 l=0/1/2 三带、各量一次敏感度，
取最小者当线。旋钮 = `environment.sh_band_gain = { l0, l1, l2 }`（默认恒等；作用点 =
renderListSystem 每帧拷 `sceneData.irradianceSH` 那一句，射程只含漫反射 IBL）。
🔴 作用点在**每帧**而不是装载期，是为了本工具能单进程扫（见下面「怎么跑」）。

## 三件读数（只用项目已有词汇，**禁止发明感知指标**）

| 读数 | 口径 | 单一来源 |
|---|---|---|
| 像素变化比例 | 任一通道不同的像素数 / 总像素数 | `regress.diff_pixels` |
| 最大 LSB | 单通道绝对差的最大值 | 同上 |
| 均值亮度变化百分比 | Rec.709 亮度（**sRGB 字节域**）均值的相对变化 | `regress.LUMA_COEFFS` |

🔴 不许 SSIM / PSNR / dE：`imgqa refuse` 明确拒绝 SSIM（带阈值的相似度 + 要存参考图 +
阈值会被讨价还价）。要一个能看的数可以，但只准**报告不准判据**。

## k 是**实测**的，不是由 g 推的

「我以为 g=1.05 就是 5% 误差」是本项目反复登记的错。真实关系是

    k(band, g) = |g − 1| × ρ(band)

ρ = 该带对出射辐照度的贡献占比（十个法向取最大模，分母 = 全带在同一范数下的最大模），
由**这张 env 图自己的系数**决定，不是 1−g。k 按定义直接算（缩放前后各积一次辐照度），
闭式 `|g−1|·ρ` 只在 selftest 里当**对账伙伴**用——两者不符就说明"余弦卷积逐带对角"这条
合法性前提被破坏了。SH 机制复用 `tools/rtgi_sky_ref.py` 里已验证的 `sh9` / `decode_rgbe`；
余弦卷积因子 A 与 10 个法向（6 轴 + 4 四面体斜向）同该文件 ①i 段，而 A 的三个字面量与
`rgl/shaders/scene.slang::irradianceSH` 函数体做**源树对账**（改了 shader 没回来改本工具
⟹ selftest 红，不是静默错）。

## 退出码只钉结构性事实（**不钉可见性**）

1. 同一档必须拿到**逐位相同的两拍**才出读数。本机实测同档连拍会**偶发**瞬态漂移（56 档里
   2 档：1 像素/3 LSB、4 像素/138 LSB；随后同档连拍 8 张 0 漂），所以两拍不同既不能读成
   结构性失败（量具在本机永远跑不完），也不能读成通过（假绿）⟹ 重拍取可复现的那对，
   并把瞬态记进账（`rounds` / `transients`）；**撞瞬态的档位占比越限即红**（见
   `cfgscan.transient_report`）——那是"本机不适合做逐位测量"的信号，不是某一档的问题。
2. k 随 |g−1| **非递减**（同带内；不单调 = 本工具的带映射或 k 实现坏了）。
3. 恒等档 k 恰为 0，且参考档日志里**没有**注入 warn（旋钮没漏到出厂路径）。
4. 每条注入档的引擎日志里**必须**有「env SH 带增益已注入」那行 warn。
   🔴 这条是**阳性锚点**：没有它，"这一档画面没变化"与"旋钮根本没接上"在像素上完全同形，
   整张表会安静地全是 0 而看起来像"这个量真的不敏感"。
5. 热重载回显的三元组**必须等于**本档请求的三元组（`sh_band_gain={a, b, c}`）。
   warn 只说"走了注入分支"，回显才说"走的是我要的那一带"——带映射写反（l1 的增益落到 l2）
   在 warn 里看不出来，而整张表的分带归因全靠这一条。
6. 扫完切回恒等再拍一张，**必须逐位等于参考档**。这条抓"半接线"：增益若同时被烘进某个
   装载期资源，判据 4/5 在扫的时候照样成立，而画面回不去。

像素变化随 |g−1| **不**要求单调（显示链的钳位/量化本来就能让像素数不单调），只出声不判红
——把它当判据会误杀，而误杀一条判据的代价是以后没人跑这条判据。

## 怎么跑（**单进程**：一次启动 + 改配置热重载 + RPC /shot）

启动一次引擎（staging 配置目录；`RGL_CONFIG_DIR` 同时就是热重载的监视目录），逐档改写
staging 里的 `scene.lua` → 等热重载回显 → `POST /shot`。本机实测：启动 12.1s、热重载 0.05s、
每拍 0.29s ⟹ 全表 38 档 ≈ **35 秒**。

🔴 早期版本走 `regress.capture`（**每档重开一次进程**），同一张表要 **8.1 分钟**——引擎启动占
12.1s 而每拍只占 0.29s，进程-per-样本等于把 40 倍的成本花在重新初始化 Vulkan 上。这条快路径
依赖旋钮住在 `SceneEnv` ctx 且作用在每帧拷贝处（判据 = tests/test_env_sh_band_gain.cppm）。

## 用法

    python3 tools/rtgi_band_threshold.py                          # 全表（3 带 × 12 档 + 参考）
    python3 tools/rtgi_band_threshold.py --bands l1 --gains 0.05,0.2   # 只跑一条带的两档
    python3 tools/rtgi_band_threshold.py --selftest               # 量具自检（无引擎、无设备）
    python3 tools/rtgi_band_threshold.py --json f.json            # 换读数落盘位置

前置：`just build` 已跑过（要 `build/rgl/rgl` 与 SPV）；env 的 .hdr 素材在场（缺了本工具
**拒跑**并说明为什么，不报一个尺度不对的 k）。配置只写 staging（**不碰受版本控制的 configs/**、
**不开可见窗**、单实例串行、跑完不需要"复原副本"这一步）。

退出码: 0 = 结构性判据全过（**与画面变不变无关**）· 1 = 前置不满足 / 结构性判据红 / 引擎没出图。
"""

from __future__ import annotations

import argparse
import dataclasses
import json
import math
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cfgscan  # 单进程扫描驱动（改配置热重载 + RPC /shot）
import smoke  # staging 目录 / 日志级别计数（复用）
import regress  # 采集层 / PNG 解码 / 逐像素差 / Rec.709 系数 / 钳位自检（复用，不另起炉灶）
import rtgi_sky_ref as sky  # SH 机制（已验证的那一份）：sh9 / decode_rgbe

ROOT = regress.ROOT
BUILD_RGL = regress.BUILD_RGL
OUT = BUILD_RGL / ".band_threshold"
SCENE_LUA = ROOT / "configs" / "scene.lua"
SCENE_SLANG = ROOT / "rgl" / "shaders" / "scene.slang"

BANDS = ("l0", "l1", "l2")
BAND_RANGE = {"l0": (0, 0), "l1": (1, 3), "l2": (4, 8)}
# 阶梯下探到 0.001 是**量出来的**：§5j 读数一显示 k ≤ 0.25% 时全图最大差恒为 1 LSB
# （8-bit sRGB 的最小一步），也就是说"首次出界"这件事整个发生在 |g−1| ≤ 0.01 这一格。
# 旧默认从 0.01 起跳，正好把候选线所在的那一段**整段跳过**——跑完只会得到"每档都有像素变"。
DEFAULT_DELTAS = (0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.10, 0.20, 0.40)

# 余弦卷积因子（逐字照 `scene.slang::irradianceSH`：π·l0 + 2π/3·l1 + π/4·l2；同
# `tools/rtgi_sky_ref.py` ①i 段的 A_L）。🔴 与 shader 的对账在 selftest ① 跑，改一端必红。
A_L = (math.pi,
       2.0 * math.pi / 3.0, 2.0 * math.pi / 3.0, 2.0 * math.pi / 3.0,
       math.pi / 4.0, math.pi / 4.0, math.pi / 4.0, math.pi / 4.0, math.pi / 4.0)

# 10 个法向 = 6 轴 + 4 四面体斜向（同 `tools/rtgi_sky_ref.py` ①i 段的 NORMALS）
_S3 = 1.0 / math.sqrt(3.0)
NORMALS = ((1.0, 0.0, 0.0), (-1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, -1.0, 0.0),
           (0.0, 0.0, 1.0), (0.0, 0.0, -1.0),
           (_S3, _S3, _S3), (-_S3, _S3, -_S3), (_S3, -_S3, -_S3), (-_S3, -_S3, _S3))

# 引擎注入档的出声行（main_wiring 热重载 / main_assets 装载各打一条 warn）。
# 🔴 这条文案是**跨语言契约**：判据 4 读它，selftest ⑦ 拿它跟 main_wiring.cppm 对账。
# 改文案 = 本工具判据 4/5 全部读成"没接上"（假归因），selftest ⑦ 会先红。
WIRE_TOKEN = "env SH 带增益已注入"

REF_SH: list = []  # 参考 radiance SH9（9 × [r,g,b]，独立投影产物；k 的分母也来自它）


class ToolError(RuntimeError):
    """可预期的失败（前置不满足 / 结构性判据红）。main 统一转退出码 1。"""


# ─────────────────────────────────────────────────────────────────────────────
# 1. 辐照度域（独立实现，不吃引擎）
# ─────────────────────────────────────────────────────────────────────────────

def norm3(v) -> float:
    return math.sqrt(sum(x * x for x in v))


def irradiance(c, n) -> list:
    """余弦卷积后沿法向 n 的辐照度：E(n) = Σ_l A_l·c_l·Y_l(n)（逐通道）。

    🔴 这就是 L1 要的那个量（`docs/rtgi_gt_参考路径追踪.md` §3 L1：GT 直接积辐照度，
    无基、无序、无归一化常数）。本函数不经过辐照度之外的任何中间表示。
    """
    out = [0.0, 0.0, 0.0]
    for l in range(9):
        y = sky.sh9(l, n[0], n[1], n[2]) * A_L[l]
        for ch in range(3):
            out[ch] += c[l][ch] * y
    return out


def scale_sh(c, dev) -> list:
    """按逐下标倍率 dev[9] 缩放系数表（对应引擎侧 applyShBandGain 的同一件事）。"""
    return [[c[l][ch] * dev[l] for ch in range(3)] for l in range(9)]


def band_dev(band: str, gain: float) -> list:
    lo, hi = BAND_RANGE[band]
    return [gain if lo <= l <= hi else 1.0 for l in range(9)]


def irr_scale(c) -> float:
    """分母：max_j ‖E(n_j)‖（与 ①i 段同一个范数口径）。"""
    return max(norm3(irradiance(c, n)) for n in NORMALS)


def band_share(c, band: str) -> float:
    """ρ(band) = 该带对出射辐照度的贡献占比 = max_j‖E_band(n_j)‖ / max_j‖E(n_j)‖。"""
    lo, hi = BAND_RANGE[band]
    only = [[c[l][ch] if lo <= l <= hi else 0.0 for ch in range(3)] for l in range(9)]
    s = irr_scale(c)
    if s <= 0.0:
        raise ToolError("参考辐照度全为 0（env 系数表是空的？）——占比无从定义")
    return max(norm3(irradiance(only, n)) for n in NORMALS) / s


def k_of(band: str, gain: float, c=None) -> float:
    """辐照度域相对误差 k = max_j ‖E(缩放) − E(参考)‖ / max_j ‖E(参考)‖（**按定义算**）。

    🔴 不取 `|g−1|·ρ` 的闭式：闭式是"余弦卷积逐带对角"这条前提的**推论**，把它当实现就等于
    用待验的前提给自己背书。两者在 selftest ③ 里对账。
    """
    ref = REF_SH if c is None else c
    if not ref:
        raise ToolError("k_of 在参考系数表算出来之前被调用了（顺序错，不是数值错）")
    dev = band_dev(band, gain)
    scaled = scale_sh(ref, dev)
    s = irr_scale(ref)
    return max(norm3([irradiance(scaled, n)[ch] - irradiance(ref, n)[ch]
                      for ch in range(3)]) / s for n in NORMALS)


# ─────────────────────────────────────────────────────────────────────────────
# 2. 环境图的 radiance SH9（独立投影；口径 = env_sh::projectRadianceSH9）
# ─────────────────────────────────────────────────────────────────────────────

def env_source() -> tuple[Path, str]:
    """从 configs/scene.lua 读环境**实际**用的那张图（不抄路径，抄了就会漂）。"""
    text = SCENE_LUA.read_text(encoding="utf-8")
    m = re.search(r'^[ \t]*hdr[ \t]*=[ \t]*"([^"]+)"', text, re.M)
    if not m:
        raise ToolError(f"{SCENE_LUA} 里没找到 environment.hdr —— 量具的 k 依赖这张图")
    rel = m.group(1)
    p = BUILD_RGL / rel
    if not p.is_file():
        raise ToolError(
            f"环境图 {p} 不在（本地素材，gitignore）。引擎会回落 faces PNG 路径，而 faces 的"
            "SH 口径（projectFacesSH9 的立方体立体角权重）与本工具复算的等距柱状口径不同源 "
            "⟹ 拒跑：报一个尺度不对的 k 比不报更坏。")
    return p, rel


def box_downsample(px, W: int, H: int, f: int):
    """面积盒式平均（**保能量**）。🔴 不许抽稀（stride）：env 图里有太阳，最亮 100 像素占全图
    能量 36.3%，抽稀直接漏掉（实测 s=4 与 s=8 差 47%）——口径红线见 `tools/rtgi_sky_ref.py`
    文件头第 ① 条；盒式 8×/16× 的实测差在 1e-3 量级，本工具用两档因子现场对账（见 --factor2）。
    """
    if f <= 1:
        return px, W, H
    w2, h2 = W // f, H // f
    out = []
    inv = 1.0 / (f * f)
    for y in range(h2):
        base = y * f * W
        for x in range(w2):
            sx = sy = sz = 0.0
            for j in range(f):
                row = base + j * W + x * f
                for i in range(f):
                    r, g, b = px[row + i]
                    sx += r
                    sy += g
                    sz += b
            out.append((sx * inv, sy * inv, sz * inv))
    return out, w2, h2


def project_radiance_sh9(px, W: int, H: int):
    """等距柱状 radiance → radiance SH9（**独立第二实现**，double）。

    口径与 `rgl/env_sh.cppm::projectRadianceSH9` 同：dΩ = (2π/W)(π/H)、权重 = cos(lat)·dΩ、
    dir = (cl·sin(lon), dy, −cl·cos(lon))、经度 = atan2(x, −z)。
    🔴 double 且**不钳上界**：引擎那个 60000 钳在 packHalf2x16 之前，是镜面立方图的存储格式
    约束，不在 SH 这条路上（见 env_sh.cppm 的分节红线）。
    """
    acc = [[0.0, 0.0, 0.0] for _ in range(9)]
    w, h = float(W), float(H)
    domega = (2.0 * math.pi / w) * (math.pi / h)
    for y in range(H):
        v = (y + 0.5) / h
        lat = (0.5 - v) * math.pi
        cl = math.cos(lat)
        dy = math.sin(lat)
        weight = cl * domega
        for x in range(W):
            u = (x + 0.5) / w
            lon = u * 2.0 * math.pi - math.pi
            dl = cl * math.sin(lon)
            dz = -cl * math.cos(lon)
            r, g, b = px[y * W + x]
            for l in range(9):
                yv = sky.sh9(l, dl, dy, dz) * weight
                acc[l][0] += r * yv
                acc[l][1] += g * yv
                acc[l][2] += b * yv
    return acc


# ─────────────────────────────────────────────────────────────────────────────
# 3. 画面侧读数（三个词，不发明第四个）
# ─────────────────────────────────────────────────────────────────────────────

def mean_luma(png) -> float:
    """Rec.709 亮度（sRGB 字节域）的均值。系数与口径同 `regress.luma_percentiles`，只是取
    均值而不是分位——**同一个 LUMA_COEFFS**，不复制第二个实现。"""
    nch = png.channels
    if nch < 3:
        raise ToolError(f"均值亮度需要 RGB 通道（实得 {nch}）")
    px = png.pixels
    cr, cg, cb = regress.LUMA_COEFFS
    n = len(px) // nch
    if n == 0:
        raise ToolError("均值亮度拿到 0 像素的图")
    total = 0.0
    for x, y, z in zip(px[0::nch], px[1::nch], px[2::nch]):
        total += cr * x + cg * y + cb * z
    return total / n


@dataclasses.dataclass
class Arm:
    band: str           # "l0"/"l1"/"l2"
    gain: float
    delta: float        # 请求的 |g − 1|（**档位名义值**，不是 abs(g−1) 的浮点差：
                        # 1.4−1.0 = 0.39999999999999991 而 1−0.6 = 0.4，用后者排序会让
                        # 同一档的正负两侧错开，把"同档两臂"读成"相邻两档"）
    k: float            # 辐照度域相对误差（实测）
    pixels: int = -1    # 与参考档的差像素数（regress.diff_pixels）
    pixel_pct: float = 0.0
    max_lsb: int = -1
    luma_pct: float = 0.0
    rounds: int = 1            # 结构性判据 1：拍到逐位相同的两拍用了几轮（>1 = 撞到瞬态）
    transients: list = dataclasses.field(default_factory=list)  # 瞬态账 [(拍号, 差异读数)]
    wired: bool = False        # 结构性判据 4
    echo: tuple = ()           # 结构性判据 5：引擎回显的**实际**增益（≠ 请求值即红）
    errors: int = 0            # 该档引擎日志里 [error] 级行数（VVL/引擎自身 error）
    sha: str = ""


# ─────────────────────────────────────────────────────────────────────────────
# 4. 采集（**单进程**：改配置热重载 + RPC /shot，驱动在 `tools/cfgscan.py`）
# ─────────────────────────────────────────────────────────────────────────────

# 热重载回显里的三元组（main_wiring 的 info 行）= 引擎**实际解析到**的增益。
# 🔴 为什么钉这一行而不是只看注入 warn：warn 只说"走了注入分支"，回显才说"走的是我要的那一
# 带"。带映射写反（l1 的增益落到 l2 上）在 warn 里完全看不出来，而整张表的分带归因全靠它。
RELOAD_ECHO = re.compile(r"sh_band_gain=\{\s*([-+0-9.eE]+)\s*,\s*([-+0-9.eE]+)\s*,"
                         r"\s*([-+0-9.eE]+)\s*\}")

KEY = "environment.sh_band_gain"


def triple_for(band: str | None, gain: float) -> tuple[float, ...]:
    """(带, 增益) → 期望的三带增益三元组。band=None = 恒等档（三带全 1）。"""
    vals = [1.0, 1.0, 1.0]
    if band is not None:
        vals[BANDS.index(band)] = gain
    return tuple(vals)


def gain_literal(band: str | None, gain: float) -> str:
    """(band, gain) → lua 表字面量 `{ l0, l1, l2 }`（**不带空格**：走 just 时会被拆词）。"""
    return "{" + ",".join(f"{v:.6g}" for v in triple_for(band, gain)) + "}"


def echo_of(tail: str) -> tuple[float, ...] | None:
    """从本档新增的日志尾部取**最后一条**热重载回显的三元组（没有 = None）。"""
    m = None
    for m in RELOAD_ECHO.finditer(tail):
        pass
    return tuple(float(x) for x in m.groups()) if m else None


def literal_triple(literal: str) -> tuple[float, ...]:
    """把写进 lua 的字面量 `{a,b,c}` 读回三元组 = **引擎该回显的那三个数**。

    🔴 期望值必须从**我们真正写出去的那个串**推，而不是从请求的浮点数推：字面量按 `%.6g`
    落盘（`1.0019788953513633` → `1.00198`），引擎解析的是那个 6 位数。拿原始浮点去比回显
    会**必然不等**——本工具第一次在非整档增益上跑就死在这（2026-10-29，SSR 机位出图脚本）。
    """
    return tuple(float(x) for x in re.findall(r"[-+0-9.eE]+", literal))


def confirm_factory(literal: str, want: tuple[float, ...] | None = None):
    """生成 cfgscan 的 confirm：等到回显出现，且三个值**正是**要注入的那三个。

    🔴 值不对时**当场 raise**而不是返回 False 继续等：回显行一旦写出来就是终态，等下去只会
    超时，而超时的归因是"这个键没接进热重载白名单"——那是**假归因**，会把"接错了带"读成
    "根本没接"。
    """
    exp = literal_triple(literal)
    if want is not None and any(abs(a - b) > 1e-5 * max(1.0, abs(b))
                                for a, b in zip(exp, want)):
        raise ToolError(f"注入字面量 {literal} 读回 {exp} 与请求的 {want} 对不上 —— "
                        "本工具的档位换算 / 字面量生成坏了（不是引擎的错）")

    def confirm(tail: str) -> bool:
        got = echo_of(tail)
        if got is None:
            return False
        if got != exp:
            raise ToolError(f"热重载回显 {got} ≠ 写进配置的 {exp} —— 引擎读到的不是本档"
                            "（键被同名键盖掉 / 解析顺序问题），整张表的分带归因不作数")
        return True

    return confirm

def monotonic_violations(vals: list) -> list:
    """非递减判据：返回 (下标, 前值, 后值) 违规清单（空 = 单调）。相等**不算**违规。"""
    return [(i, vals[i - 1], vals[i]) for i in range(1, len(vals))
            if vals[i] < vals[i - 1] - 1e-15]


# ─────────────────────────────────────────────────────────────────────────────
# 5. 量具自检（判据工具自己要有自检 —— skill rgl-test-discipline 同一条纪律）
# ─────────────────────────────────────────────────────────────────────────────

def selftest(quiet: bool = False) -> None:
    def say(*a):
        if not quiet:
            print("[band] selftest:", *a)

    # ① A_L ↔ scene.slang::irradianceSH 源树对账（改了 shader 没回来改本工具 ⟹ 红）
    body = SCENE_SLANG.read_text(encoding="utf-8")
    at = body.find("float3 irradianceSH(float3 n)")
    if at < 0:
        raise ToolError("selftest: scene.slang 里找不到 irradianceSH —— 对账空转")
    seg = body[at:at + 2000]
    for lit, want in (("3.14159265", math.pi), ("2.09439510", 2.0 * math.pi / 3.0),
                      ("0.78539816", math.pi / 4.0)):
        if lit not in seg:
            raise ToolError(f"selftest: irradianceSH 函数体里没有了 {lit} —— 余弦卷积因子改了，"
                            "本工具的 A_L 与整张 k 表全部作废，先同步再跑")
        if abs(float(lit) - want) > 1e-6:
            raise ToolError(f"selftest: 字面量 {lit} 与 math.pi 推出的 {want} 差太多")
    if abs(A_L[0] - math.pi) > 1e-12 or abs(A_L[1] - 2.0 * math.pi / 3.0) > 1e-12 \
            or abs(A_L[4] - math.pi / 4.0) > 1e-12:
        raise ToolError("selftest: 本文件自己的 A_L 写错了")
    say("A_L ↔ irradianceSH 字面量对账 ok")

    # ② SH 基的 l1 顺序 = y,z,x（钉 sky.sh9 没被改成 x,y,z；顺序错 = k 的带归属错）
    if sky.sh9(1, 1.0, 0.0, 0.0) != 0.0 or sky.sh9(3, 1.0, 0.0, 0.0) == 0.0:
        raise ToolError("selftest: sh9 的 l1 顺序不是 y,z,x（下标 1 该吃 y、下标 3 该吃 x）")
    if sky.sh9(2, 0.0, 0.0, 1.0) == 0.0 or sky.sh9(1, 0.0, 1.0, 0.0) == 0.0:
        raise ToolError("selftest: sh9 的 l1 三分量不是 (y,z,x)")
    say("sh9 的 l1 = y,z,x 顺序 ok")

    # ③ k 的闭式对账：k(band,g) == |g−1|·ρ(band)（三带 × 六档 × 正负两侧）。这是"余弦卷积
    #    逐带对角"这条合法性前提的机器判据——它要是错了，"缩辐亮度带 = 缩辐照度带"就不成立。
    fake = [[float(l + 1), 0.25 * l + 0.1, -0.05 * l] for l in range(9)]
    global REF_SH
    saved, REF_SH = REF_SH, fake
    try:
        for band in BANDS:
            rho = band_share(fake, band)
            if not 0.0 < rho < 5.0:
                raise ToolError(f"selftest: {band} 的占比 ρ={rho} 不在合理带内")
            for d in (0.01, 0.05, 0.4):
                for g in (1.0 + d, 1.0 - d):
                    got, want = k_of(band, g), d * rho
                    if abs(got - want) > 1e-12 * max(1.0, want):
                        raise ToolError(f"selftest: k({band},{g}) = {got} ≠ |g−1|·ρ = {want}")
            if k_of(band, 1.0) != 0.0:
                raise ToolError(f"selftest: 恒等档 k({band},1) 不是恰 0")
        # 带之间必须分得开（三条 ρ 全等 = 带映射根本没起作用）
        shares = {b: band_share(fake, b) for b in BANDS}
        if len({round(v, 12) for v in shares.values()}) == 1:
            raise ToolError(f"selftest: 三带占比完全相同 {shares} —— 带映射是摆设")
        say("k = |g−1|·ρ 闭式对账 ok（三带 × 六档 + 恒等档恰 0 + 三带互异）")
    finally:
        REF_SH = saved

    # ④ 单调性判据自己要有牙：造一条非单调序列必须被抓住（反向用例）
    if monotonic_violations([0.1, 0.2, 0.15, 0.4]) == []:
        raise ToolError("selftest: 单调性判据对明显的乱序不红 = 这条判据是摆设")
    if monotonic_violations([0.1, 0.2, 0.2, 0.4]) != []:
        raise ToolError("selftest: 单调性判据把相等读成违规（应为**非**递减）")
    say("单调性判据正反两半 ok")

    # ⑤ PNG 编解码往返 + 两个画面算子（读图器坏了 = 整张表的像素读数全错，而错法与
    #    "这一档真的没变化"完全同形；skill 里"判据工具自己要有自检"那条）
    for filt in (0, 1, 2, 3, 4):
        w, h, nch = 7, 3, 4
        raw = bytes((i * 37 + 11) % 256 for i in range(w * h * nch))
        back = regress.png_decode_bytes(regress.png_encode(w, h, nch, raw, filt))
        if back.pixels != raw:
            raise ToolError(f"selftest: PNG filter {filt} 编解码往返不一致")
    black = regress.png_decode_bytes(regress.png_encode(4, 4, 4, bytes(4 * 4 * 4), 0))
    white = regress.png_decode_bytes(regress.png_encode(4, 4, 4, bytes([255] * 4 * 4 * 4), 0))
    if mean_luma(black) != 0.0 or abs(mean_luma(white) - 255.0) > 1e-9:
        raise ToolError("selftest: 均值亮度算子在纯黑/纯白上不是 0/255（Rec.709 三系数和 = 1）")
    d = regress.diff_pixels(black, white)
    if d.pixels != 16 or d.max_lsb != 255:
        raise ToolError(f"selftest: 逐像素差在 4×4 全黑/全白上读到 {d}（应 16 像素 / 255 LSB）")
    same = regress.diff_pixels(black, black)
    if same.pixels != 0:
        raise ToolError("selftest: 同一张图自己与自己比不是 0 像素差")
    say("PNG 往返 / 均值亮度 / 逐像素差 ok")

    # ⑥ 配置字面量的形状（写坏 lua 表 = 引擎读不到 = 整批档位静默跑在恒等上）
    if gain_literal("l0", 1.05) != "{1.05,1,1}" or gain_literal("l2", 0.9) != "{1,1,0.9}":
        raise ToolError(f"selftest: 注入字面量坏了：l0→{gain_literal('l0', 1.05)} "
                        f"l2→{gain_literal('l2', 0.9)}")
    if " " in gain_literal("l1", 1.05):
        raise ToolError("selftest: 注入字面量里有空格（走 just 会被拆词）")
    if gain_literal(None, 1.0) != "{1,1,1}":
        raise ToolError("selftest: 恒等档字面量不是 {1,1,1}（收尾复核那一档会写错）")
    say("注入字面量 ok")

    # ⑥b 🔴 **非整档**增益的字面量往返（2026-10-29 实测死过：拿原始浮点去比引擎按 6 位有效
    #     数字打出的回显 ⟹ 必然不等，SSR 机位出图脚本第一次跑就炸在这）。判据 = 期望值必须从
    #     **真正写进配置的那个串**推；同时"字面量与请求值差太多"仍要能红（那是换算坏了）。
    want_odd = (1.0 + 0.001 / 0.505332, 1.0, 1.0)
    lit_odd = gain_literal("l0", want_odd[0])
    if literal_triple(lit_odd) == want_odd:
        raise ToolError(f"selftest: 字面量 {lit_odd} 竟精确等于原始浮点 —— %.6g 没生效？")
    try:
        confirm_factory(lit_odd, want_odd)
    except ToolError as exc:
        raise ToolError(f"selftest: 非整档增益被档位换算自检误杀（容差不该比 6 位有效数字更严）：{exc}")
    if literal_triple("{1.00198,1,1}") != (1.00198, 1.0, 1.0):
        raise ToolError("selftest: literal_triple 解析字面量坏了")
    try:
        confirm_factory("{1,1.05,1}", (1.0, 1.5, 1.0))   # 带放错 = 必须红
        raise ToolError("selftest: 字面量与请求值差 50% 竟没被抓住 = 那条换算判据是摆设")
    except ToolError as exc:
        if "摆设" in str(exc):
            raise
    say("非整档字面量往返 ok（含反向用例：带放错必须红）")

    # ⑦ 🔴 日志契约对账：本工具靠**两行日志**做分档归因（warn = 接上了；info 回显 = 接的是
    #    我要的那一档）。文案一改，判据 4/5 会一起变成"永远等不到"，而失效形态是 30s 超时后
    #    报"旋钮没接进热重载白名单"——一句**假**归因。所以在离线自检里先核对源码里还有这两行。
    wiring = (ROOT / "rgl" / "main_wiring.cppm").read_text(encoding="utf-8")
    if WIRE_TOKEN not in wiring:
        raise ToolError(f"selftest: main_wiring.cppm 里没有了「{WIRE_TOKEN}」——注入档的出声"
                        "文案改了，本工具的判据 4 会全部读成「没接上」（假归因），先同步再跑")
    if "sh_band_gain=" not in wiring:
        raise ToolError("selftest: main_wiring.cppm 的热重载回显里不再有 sh_band_gain= ——"
                        "判据 5（回显等于请求值）会一直等到超时，先同步再跑")
    if RELOAD_ECHO.pattern.find("sh_band_gain") < 0:
        raise ToolError("selftest: 本文件 RELOAD_ECHO 的正则已经不认 sh_band_gain 了")
    say("日志契约（warn 文案 + info 回显键名）↔ main_wiring.cppm 对账 ok")


# ─────────────────────────────────────────────────────────────────────────────
# 6. 主流程
# ─────────────────────────────────────────────────────────────────────────────

def compute_reference(factor: int, factor2: int) -> dict:
    """解码 env 图 → 独立投影 radiance SH9 → 逐带占比 ρ（两档降采样对账精度）。"""
    global REF_SH
    path, rel = env_source()
    print(f"[band] 环境图 = {rel}（口径 = 等距柱状 radiance SH9，与 projectRadianceSH9 同源）")
    t0 = time.monotonic()
    W, H, px = sky.decode_rgbe(path)
    print(f"[band]   解码 {W}x{H} 用时 {time.monotonic() - t0:.1f}s")
    out = {"path": str(path), "width": W, "height": H, "share": {}, "share_drift": {}}
    for f in (factor, factor2):
        t1 = time.monotonic()
        dpx, dw, dh = box_downsample(px, W, H, f)
        c = project_radiance_sh9(dpx, dw, dh)
        out["share"][f"{f}x"] = {b: band_share(c, b) for b in BANDS}
        if f == factor:
            REF_SH = c
            out["sh9"] = [list(v) for v in c]
        print(f"[band]   投影（盒式 {f}x → {dw}x{dh}）用时 {time.monotonic() - t1:.1f}s "
              f"c0 = ({c[0][0]:.4f}, {c[0][1]:.4f}, {c[0][2]:.4f})")
    for b in BANDS:
        a = out["share"][f"{factor}x"][b]
        c2 = out["share"][f"{factor2}x"][b]
        out["share_drift"][b] = abs(a - c2)
        print(f"[band]   ρ({b}) = {a * 100:.4f}%（降采样精度对账：与 {factor2}x 档差 "
              f"{abs(a - c2) * 100:.5f} 个百分点）")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="rtgi_band_threshold",
                                 description=__doc__.splitlines()[0])
    ap.add_argument("--gains", help="逗号分隔的 |g−1| 档位（默认 " + ",".join(str(d) for d in DEFAULT_DELTAS) + "）")
    ap.add_argument("--bands", help="逗号分隔的带（默认 " + ",".join(BANDS) + "）")
    ap.add_argument("--runs", type=int, default=2,
                    help="每档每轮拍几拍（默认 2：可复现判据要两拍；撞瞬态会自动重拍）")
    ap.add_argument("--factor", type=int, default=8, help="SH 投影的盒式降采样因子（默认 8）")
    ap.add_argument("--factor2", type=int, default=16, help="精度对账用的第二档因子（默认 16）")
    ap.add_argument("--json", help=f"读数落盘路径（默认 {OUT / 'table.json'}）")
    ap.add_argument("--selftest", action="store_true", help="只跑量具自检（无引擎）")
    ap.add_argument("--no-selftest", action="store_true", help="跳过自检（只在你正在改自检本身时用）")
    ap.add_argument("--quiet", action="store_true", help="压掉 regress 的逐次打印")
    args = ap.parse_args(argv)

    if args.selftest:
        selftest(quiet=False)
        print("[band] selftest 全过")
        return 0
    if not args.no_selftest:
        selftest(quiet=True)

    deltas = tuple(float(x) for x in args.gains.split(",")) if args.gains else DEFAULT_DELTAS
    bands = tuple(b.strip() for b in args.bands.split(",")) if args.bands else BANDS
    for b in bands:
        if b not in BANDS:
            raise ToolError(f"未知带 {b!r}（可选 {BANDS}）")

    regress.selftest(quiet=True)  # 采集层自己的自检（PNG 解码 / 钳位判据），复用不重写

    print(f"[band] 主机 {time.strftime('%Y-%m-%d %H:%M')} · |g−1| ∈ {list(deltas)} · 带 {list(bands)}"
          f" · 每档 {args.runs} 跑")
    refinfo = compute_reference(args.factor, args.factor2)

    with cfgscan.Scanner(quiet=args.quiet, out_dir=OUT) as scan:
        # ── 参考档（恒等）：拍到可复现 + 日志里**不许**出现注入 warn ──
        print("\n[band] 采集参考档（恒等 {1,1,1}，出厂 configs/scene.lua 里就写着）")
        ref_arm = scan.arm("bt_ref", None, None, runs=max(2, args.runs))
        ref_wired = WIRE_TOKEN in ref_arm.tail
        if ref_wired:
            raise ToolError("参考档日志里出现了「带增益已注入」——恒等档走了注入分支，"
                            "出厂画面已经不是出厂画面（先修引擎再量线）")
        if ref_errors := len(smoke.count_severities(ref_arm.tail)[0]):
            raise ToolError(f"参考档引擎日志有 {ref_errors} 行 [error] —— 参考帧本身就不干净，"
                            "在它上面量出来的整张表不作数（先修 error）")
        ref = ref_arm.img()
        total_px = ref.width * ref.height
        ref_luma = mean_luma(ref)
        ok, note = regress.clamp_verdict(*regress.clamp_stats(ref))
        print(f"[band] 参考档：{total_px} 像素 · 均值亮度 {ref_luma:.4f} · 钳位自检 {note} · "
              f"哈希 {ref_arm.sha[:12]}")
        if not ok:
            raise ToolError("参考帧零分辨力（钳位）——这张图对上游差异没有分辨力，在它上面量出来的"
                            "任何 k→画面 曲线都是假绿（债-141 的形态：出厂全白 8 天而三道全绿）")

        # ── 逐带逐档（同一个进程内换配置，每档 = 改文件 + 等回显 + 拍到可复现）──
        arms: list[Arm] = []
        for band in bands:
            for d in deltas:
                for g in sorted({round(1.0 + d, 9), round(1.0 - d, 9)}, reverse=True):
                    lit = gain_literal(band, g)
                    a = scan.arm(f"bt_{band}_{g:.4f}", KEY, lit, runs=args.runs,
                                 confirm=confirm_factory(lit, triple_for(band, g)))
                    img = a.img()
                    dd = regress.diff_pixels(ref, img)
                    arms.append(Arm(
                        band=band, gain=g, delta=d, k=k_of(band, g),
                        pixels=dd.pixels, pixel_pct=100.0 * dd.pixels / total_px,
                        max_lsb=dd.max_lsb,
                        luma_pct=100.0 * (mean_luma(img) - ref_luma) / ref_luma,
                        rounds=a.rounds, transients=a.transients,
                        wired=WIRE_TOKEN in a.tail, echo=echo_of(a.tail) or (),
                        errors=len(smoke.count_severities(a.tail)[0]), sha=a.sha))
                    print(f"[band] {band} g={g:.4f} → k={arms[-1].k * 100:.4f}% 像素差={dd} "
                          f"均值亮度={arms[-1].luma_pct:+.5f}% 轮次={a.rounds} "
                          f"接线出声={arms[-1].wired}")

        # ── 收尾复核：切回恒等必须**逐位**等于参考档 ────────────────────────────
        # 这条抓的是「半接线」形态：增益若同时被烘进某个装载期资源（env cubemap / SH 缓存），
        # 每帧拷贝处改回去也改不干净——回显照样报 {1,1,1}、warn 照样消失，而画面回不去。
        # 只靠「参考档没 warn」+「注入档有变化」两条抓不到它（两者在切走时都成立）。
        print("\n[band] 收尾复核：切回恒等，必须逐位等于参考档")
        back_lit = gain_literal(None, 1.0)
        back = scan.arm("bt_back", KEY, back_lit, runs=2,
                        confirm=confirm_factory(back_lit, triple_for(None, 1.0)))
        back_diff = regress.diff_pixels(ref, back.img())
        back_wired = WIRE_TOKEN in back.tail
        print(f"[band] 回恒等：{back_diff} · 注入 warn={back_wired}（应为 False）")
    # ── 结构性判据（**只有**结构性事实，没有可见性阈值）────────────────────────
    bad: list[str] = []
    for a in arms:
        if a.pixels < 0:
            bad.append(f"{a.band} g={a.gain:.4f} 与参考档**形态不同**（尺寸/通道数变了）"
                       "——差像素数读成 -1，本档的三条读数全部不作数")
        if a.errors:
            bad.append(f"{a.band} g={a.gain:.4f} 引擎日志有 {a.errors} 行 [error] —— "
                       "报错帧上的画面读数不作数（先修 error 再量线）")

        if not a.wired:
            bad.append(f"{a.band} g={a.gain:.4f} 引擎日志没有注入 warn（旋钮没接上？）")
        if a.echo != triple_for(a.band, a.gain):
            bad.append(f"{a.band} g={a.gain:.4f} 引擎回显 {a.echo} ≠ 请求的 "
                       f"{triple_for(a.band, a.gain)}（带映射或解析错位，本档的 k 归因不作数）")
    if back_diff.pixels != 0:
        bad.append(f"切回恒等后与参考档差 {back_diff} —— 增益被烘进了某个装载期资源，"
                   "每帧拷贝处改不回去（半接线形态：扫的时候画面会变，扫完画面回不去）")
    if back_wired:
        bad.append("切回恒等这一档的日志里仍有注入 warn —— 恒等档走了注入分支，"
                   "出厂画面已经不是出厂画面")
    for band in bands:
        # 同档内先 >1 那臂（与扫描顺序一致，可对照）
        seq = sorted([a for a in arms if a.band == band], key=lambda a: (a.delta, -a.gain))
        for i, p, v in monotonic_violations([a.k for a in seq]):
            bad.append(f"{band} 的 k 随 |g−1| 非单调：下标 {i} 处 {p:.8f}→{v:.8f}")
        for i, p, v in monotonic_violations([a.pixels for a in seq]):
            print(f"[band] ⚠ {band} 的**像素变化**随 |g−1| 非单调：{p}→{v} 像素（只出声不判红："
                  "显示链的钳位/量化本来就能让像素数不单调，把它当判据会误杀）")

    # 瞬态占比（判据 1 的全局面孔）：单档撞瞬态是运气，撞面太宽就说明本机/本构建不适合逐位测量
    t_txt, t_bad = cfgscan.transient_report(arms)
    print(f"[band] {t_txt}")
    if t_bad:
        bad.append(f"瞬态漂移占比越限（{t_txt}）——本机/本构建的截图不确定到无法测量，"
                   "先量同构建地板 just regress floor 再回来量线")

    # ── 表 ──
    print("\n════════ (带, g) → (k, 像素变化, 最大 LSB, 均值亮度) ════════")
    print(f"{'带':<5}{'g':>9}{'|g-1|':>9}{'k 辐照度域':>13}{'像素变化':>12}"
          f"{'最大LSB':>9}{'均值亮度':>12}  可复现/接线")
    print(f"{'参考':<5}{1.0:>9.4f}{0.0:>9.4f}{0.0:>12.4f}%{0.0:>11.5f}%{0:>9}"
          f"{0.0:>11.5f}%  ok/ok（无注入 warn）")
    for band in bands:
        # 同档内先 >1 那臂（与扫描顺序一致，可对照）
        seq = sorted([a for a in arms if a.band == band], key=lambda a: (a.delta, -a.gain))
        for a in seq:
            print(f"{a.band:<5}{a.gain:>9.4f}{a.delta:>9.4f}{a.k * 100:>12.4f}%"
                  f"{a.pixel_pct:>11.5f}%{a.max_lsb:>9}{a.luma_pct:>+11.5f}%"
                  f"  {'ok' if a.rounds == 1 else f'🔁x{a.rounds}'}/"
                  f"{'ok' if a.wired else '🔴没接上'}")
        first = next((a for a in seq if a.pixels > 0), None)
        zeros = [a for a in seq if a.pixels == 0]
        print(f"[band] {band} 候选线读数（**不是**判据）：首次出现非零像素变化的档 = "
              + (f"g={first.gain:.4f}（|g−1|={first.delta:.3f}）→ k={first.k * 100:.4f}%，"
                 f"像素变化 {first.pixel_pct:.5f}%，最大 {first.max_lsb} LSB，"
                 f"均值亮度 {first.luma_pct:+.5f}%" if first else "无（本表所有档像素级不可见）"))
        if zeros:
            a = zeros[-1]
            print(f"[band] {band} 下界读数：最后一个零像素变化的档 = g={a.gain:.4f}"
                  f"（|g−1|={a.delta:.3f}）→ k={a.k * 100:.4f}%")
        rho = refinfo["share"][f"{args.factor}x"][band]
        print(f"[band] {band} 的占比 ρ = {rho * 100:.4f}%（k = |g−1|·ρ ⟹ k **不等于** |g−1|）")

    print("\n[band] 🔴 本表**不含**任何可见性阈值。候选线 = 每带那两行读数（首次非零 / 最后一个零）"
          "夹出的区间；最终取哪条由 owner 连同读数一起拍（债-175）。")

    payload = {
        "generated": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "config": {"deltas": list(deltas), "bands": list(bands), "runs": args.runs,
                   "factor": args.factor, "factor2": args.factor2},
        "reference": {"sha256": ref_arm.sha, "pixels": total_px,
                      "mean_luma": ref_luma, "rounds": ref_arm.rounds,
                      "transients": ref_arm.transients,
                      "wire_warn": ref_wired, "env": refinfo["path"],
                      "sh9": refinfo.get("sh9"), "band_share": refinfo["share"],
                      "band_share_drift": refinfo["share_drift"]},
        "back_to_reference": {"pixels": back_diff.pixels, "max_lsb": back_diff.max_lsb,
                              "wire_warn": back_wired, "sha256": back.sha},
        "arms": [dataclasses.asdict(a) for a in arms],
        "transient_report": t_txt,
        "structural_failures": bad,
        "note": "本表不含可见性阈值；候选线由 owner 拍（债-175）",
    }
    dst = Path(args.json) if args.json else OUT / "table.json"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(json.dumps(payload, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"[band] 读数落盘：{dst}")

    if bad:
        print(f"\n[band] 🔴 结构性判据 {len(bad)} 条红：")
        for b in bad:
            print(f"[band]   · {b}")
        return 1
    print("[band] 结构性判据全过（逐位可复现 / k 非递减 / 恒等档为 0 且不出声 / 每档接线出声 / "
          "回显等于请求值 / 切回恒等逐位复原）")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ToolError, regress.RegressError) as exc:
        print(f"[band] {exc}", file=sys.stderr)
        sys.exit(1)
