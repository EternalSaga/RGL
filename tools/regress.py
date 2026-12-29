#!/usr/bin/env python3
"""逐位/相似度回归工具（`just regress`，stdlib-only；比对算子 2026-11-17 换成 SSIM）。

**还债 债-09**（`docs/还债总账.md` §1 已结案索引），并顺带把时域线的**位比可用面**实测划清（债-46 因此否决下线）：

- **债-09**：本项目最高频的验收动作「改完确认画面逐位不变」一直靠手工 `git stash`
  双构建 + 手算 `sha256sum`。手工口径有两个结构性缺陷：① 慢且容易漏一半（只跑了改动
  侧）；② **只比哈希**——哈希不同既可能是本批改的，也可能是本机既有的 run-to-run
  漂移（2026-10-09 实测：默认配置连拍 14 次有 2 次出现 1 像素 ≤4 LSB 漂移，改动前后
  两个二进制各占 1 次 ⟹ 与任何改动无关）。本工具把「同构建地板」变成一条常驻读数，
  于是"差异"带**归因**而不只是带颜色。
- **债-46（已否决）**：时域滤波曾被记有三个位级出口（lag-N 同相位逐位相同 / 恒等式门 / 预热无关性）。
  `burst` 把「lag-N 逐位相同」做成了一条读数，且**周期是
  量出来的不是写死的**——TAA 的 Halton 周期 16（`kdx/taa_jitter.cppm`），而 FSR 的位数
  随上屏/渲染比变化（0.75 档实测 14，见 `configs/runtime.lua` fsr 块）。写死一个数就是
  给下一次换档埋雷。
  ⚠ **本工具第一次跑就把出口 ① 判红**：`aa=taa` 交付档同相位仍差 1-2 像素 / 恰 1 LSB
  （同进程 lag-16 与跨进程 `delay_frames` 差 16 的倍数两种问法都是），原"逐位相同"是从
  残差指标推断的。**带时域历史的档不做位比**（用户口径：对时域抗锯齿做 bit-identical 无意义）
  ⟹ 这条只更正账、不立案。工具因此自带**异相位对照**（`_lag_control`）把两种红分开：
  "周期不是 N" 与 "周期对但有 1 LSB 漂移"——周期照样量（它是统计判据的输入），只是不当闸门。

**判据口径（不许讨价还价的部分）**

1. **比对算子 = SSIM ≥ 标定档**（2026-11-17 用户裁决；此前这一条写的是"判据 = 逐位相同，没有
   PSNR/SSIM"）。**逐位哈希照旧打印，只作旁证不参与判定**——换掉它的不是口径偏好，是实测：
   门关（legacy 尾）档**同一构建、同一落帧**连采出过 3–5 种 `.bin` 哈希（HEAD 构建自己就复现，
   与被测改动无关），而同批 8-bit PNG 的 SSIM = 1.0000000000 ⟹ 漂移只在浮点末位；逐位算子在那条
   臂上不是"零容差"而是**随机红**。判定用的数由 `imgqa ssim` 给（**本工具不重写第二份 SSIM**）。
   🔴 **档位不许现调**：`SSIM_GATE_MIN`（本文件是它唯一的可执行出处）由两个实测锚夹出来——
   本机地板（同配置两跑）与灵敏度锚点（已知可见变化那一对），数字与复现命令见该常量注释与
   `tools/imgqa/data/judgments.lua` 的 `ssim-similarity`。
   ⚠ 放宽的只有**比对算子**：钳位自检（判据 5）与「差异 ⊆ 地板」的归因一个字没松——"红得起来"这件事现在
   全靠它们，所以 `selftest` 里给 SSIM 加了三条阳性锚点（判据工具会往**绿**的方向坏）。
2. **不存 golden**：本工具不在仓库里存任何参考图或参考哈希。`--expect` 只接受**你**从
   文档抄来的哈希前缀（红线 A 全文在 `git:docs/archive/phase13_plan.md` §1.20），工具不替你记基线
   ——记了就会过期，过期就会被讨价还价。
3. **同会话双构建**：`ab` 的两个二进制在同一次调用里各自 `just build`、同一台机器、
   同一驱动下跑完。跨会话的"上次那张图"不算基线。
4. **文件哈希相等 ⟹ 像素相等**。这是**证明**不是假设：PNG 无损 ⟹ 文件是像素的函数，
   同一张文件不可能解出两幅不同的图。反向不成立（libpng 版本/设置变了会让同一幅图写出
   不同字节），所以**只在文件哈希不同时才解码**去分「像素变了」还是「编码变了」。
   这条懒解码让常见路径零解码开销（1280×720 纯 Python 解一张约 2s，`floor --runs 5`
   会省掉十次）。
5. **先问这张图有没有分辨力**（债-141 工作包 2，`clamp_stats` / `resolvable`）：钳位帧
   （纯白 ≥ 10% 或纯黑 ≥ 50%）上「逐位相同」是**假绿**——2026-10-21 出厂画面整帧钳到白
   （env faces SH 漏归一 ×6.5e4），`smoke` / `test` / `regress` 全绿了 8 天，比的正是
   白屏帧上的 sha1。ab/floor/burst 每条都在 **sha 比对之前**跑 `clamp_gate`，钳位 ⟹
   退出码 FAIL，**即使两侧逐位相同**。⚠ 比对算子本身一个字没改（逐位红线不动，
   → skill `kdx-verify`）：加的是「被比的图够不够格被比」这一层。
   本工具的三条子命令**两侧都判**（它没有靶配置入口，`--set` 只开门不改构图）；
   smoke 侧黑/白的不对称射程（合成靶与 gbuf 直读图的大片纯黑是设计态）见 `clamp_state`。

6. **先问这两个数比的是不是同一帧**（2026-11-17 实测，换 SSIM 时顺带量出来的）：`--frames N`
   的采集口径是"轮询到 frame ≥ N 之后的**下一次收单**"= 墙钟决定帧号。默认出厂档同构建连跑 5 次
   落帧为 **8/9/10**（3 种文件哈希），于是"同构建地板"比的是**不同帧**，实测 SSIM 只有
   **0.9974**；而把落帧钉住（同一 frame=8 的三次）是 **3/3 逐位相同**。地板烂到那个程度时，
   任何阈值都无法"既放行漂移、又拦住真改动"（本机真改动档 = 0.9989）。
   ⟹ 需要**分辨得出改动**的档请用 `--start-frame N`（精确帧号，债-89；`/shotburst` 的
   `start_frame`，实测时域档钉住帧号后逐位可复现）。不带它 = 本臂只能拦粗改动，工具会在结论里
   把这句话打印出来，不静默当"验过了"。

**归因四态**（`ab` 的结论；2026-11-17 起第四态才是 FAIL）

| 结论 | 含义 |
|---|---|
| 逐位相同 | 两侧同一哈希（SSIM 恒为 1.0，不必测） |
| SSIM ≥ 标定档 | 有逐位漂移但**仍是同一张图** ⟹ PASS（旁证照报：哈希种类、最大 LSB、bbox） |
| 差异 ⊆ 地板 | 跨构建 SSIM 低于档，但不差于同构建地板 ⟹ 本臂**地板自己**就跌破档（多半是判据 6 的落帧不确定）⟹ **PASS 但出声**，并点名怎么恢复分辨率 |
| SSIM < 地板 | 跨构建比同构建还不像 ⟹ **本批引入**，FAIL |

**采集层不另起炉灶**：staging 配置、跑引擎（RPC `/shot` 出图 + `/quit` 退出）、error 行计数、
旗标守卫全部 `import smoke` 复用（债-64 登记的就是"采集实现五份副本"，本工具是第六份的风险由
这个 import 消掉）。RPC 端点的 HTTP 本体也只有本文件的 `_rpc` 一份——smoke 反向**延迟** import
它（`regress` 模块级 import `smoke`，反写在模块级就是循环 import）。
只有 `/shotburst` 连拍是本工具独有：`smoke` 一次一张，量不了连续帧。

**债-199 第二半：`raw` = raw 附件面的常驻门**（与上面 PNG/SSIM 那条门互补，不共用判据）：
 `imgqa rawdiff` 吃四份 `/readback` 产物（每臂两次同构建：A1/A2/B1/B2），逐附件自校准抖动地板后
 判跨臂差异。本子命令只做**采集 + 透传判定**，判据口径一个字不在 Python 里重写。三件不可谈：
 ① `--start-frame` **必填**——四份落的不是同一帧时"逐位相同"是假证据（引擎已把落帧回显在
    manifest.frame，这里逐个核对）；不给直接报错，不猜一个默认帧号。
 ② `--attachments` **必填**——它定义"哪些附件是测试对象"；给了不在图里的名字 = 404 硬失败。
 ③ 任一前置失败（引擎退出码 / 日志 [error] / HTTP 非 200 / manifest.frame ≠ N / rawdiff rc=3）
    **硬失败并点名**；rawdiff 不在场（imgqa 未编）同样硬失败，绝不跳过或回落成"只看 PNG"。
 实测过的 split 门关档配方（本机 2026-11-22，denoise_shape=true + denoise_split_tail=false；
 2026-12-09 起 legacy 动态 RTGI 退役，`rtgi.restir` 键已删除，`rtgi.realtime` 开即 ReSTIR；
 `/readback` 回 200、15 个文件、manifest.frame=64）:
    just regress raw --ref HEAD --runs 2 --start-frame 64 \
      --set rtgi.denoise_shape=true --set rtgi.denoise_split_tail=false \
      --attachments rtgi_fixed,rtgi_fixed2,rtgi_denoise_radiance,rtgi_denoise_accum,rtgi_diffuse,rtgi_diffuse_full,rtgi_hitdist,gbuffer_metalrough,gbuffer_albedo,rtgi_denoise_guides0,rtgi_denoise_len,rtgi_denoise_accum2
 名单来源 = 按 `raw_image::kRawReadbackOptionalAttachments` 全集点名后由引擎逐枚试出来
 （不是从 /state 猜：capabilities 只说"图里有没有"，不说"落盘认识哪种数据语义"）。

用法:
    just regress selftest                     量具自检（任何判定前也会自动先跑一遍）
    just regress floor [--runs 5]             同一构建跑 N 次 = 噪声地板（逐位 + SSIM 两种口径）
    just regress ab    [--ref HEAD] [--runs 3]  同会话双构建 + 归因（判定 = SSIM ≥ 标定档）
    just regress burst [--n 32] [--lag 16]    连拍 N 帧，量最小同相位周期
    just regress raw --ref <sha> --start-frame N --attachments a,b [--runs 2]  raw 面双构建门
    配置旗标与 just smoke 同源：--aa --size --frames --clip --render-scale --start-frame
                         --config-base …（--start-frame N = 精确帧号采集，需要"分辨得出改动"的档用它，判据 6）

退出码: 0 = 通过（逐位相同，或 SSIM ≥ 标定档 / 差异 ⊆ 地板）且自检过 ·
        1 = SSIM 低于地板（本批引入）/ 零分辨力（钳位）/ 自检不过 / 前置不满足。
"""

from __future__ import annotations

import argparse
import contextlib
import dataclasses
import hashlib
import json
import os
import platform
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import smoke  # 采集层复用（见模块 docstring 末段）

ROOT = smoke.ROOT
BUILD_KDX = smoke.BUILD_KDX
OUT = BUILD_KDX / ".regress"  # 本工具的产物目录（build/ 已 gitignore）
RAW_OUT = OUT / "raw"  # `regress raw` 的四份采集：raw/<arm>/r<n>/（每跑起跑前清空）

# 判定用的比对算子（2026-11-17 起 = SSIM，见模块 docstring 判据 1）。**Python 侧不重写第二份
# SSIM**：两份实现迟早漂成两个判据，而这条判据现在背着门禁。它由 `just tools-check` 产出
# （imgqa 是 EXCLUDE_FROM_ALL，不进 just build），不在场 ⟹ 本工具**硬失败**，绝不"回落到逐位"。
IMGQA = ROOT / "build" / "tools" / "imgqa" / ("imgqa.exe" if os.name == "nt" else "imgqa")

# 判定档 = **1 − 5e-5**。标定 = 两个实测锚的几何中点（2026-11-17，主机 strixhalo-gentoo /
# Radeon 8060S + RADV STRIX_HALO；逐条读数与复现命令 → `tools/imgqa/data/judgments.lua` 的
# `ssim-similarity` + `docs/还债总账.md` 债-196）：
#   · 地板（同构建、**同落帧**）：交付 PNG 3/3 逐位相同（SSIM 恰 1.0）；门关档 raw 的浮点末位漂移
#     最差 = `.bin` 线性域 0.9999999924、同批 PNG 可视化 0.9999999938 ⟹ 距 1 约 8e-9
#   · 灵敏度（已知真改动）：varm 补丁交付图 vs HEAD 交付图 = **0.9988773386**（距 1 约 1.1e-3；
#     区域表实测"湿面近景有实感变化"那一对）；门开 vs 门关的 raw diffuse = **0.5676026759**
#   ⟹ 1−5e-5 距地板 6.6e3 倍、距灵敏度 22 倍：两侧各留一个数量级以上，不贴任何一边。
# 🔴 这个数字**不许为了让某次运行变绿而改**；要改只能重做上面两个实测（判据 1 末句）。
# ⚠ 它只在"同落帧"的前提下有意义：默认轮询采集（`--frames`）的地板实测低到 0.9974（判据 6）。
SSIM_GATE_MIN = 0.99999

PNG_SIG = b"\x89PNG\r\n\x1a\n"
# color type → **每像素字节数**（PNG 里灰度+alpha 是 2 字节/像素，别按"1 个灰度通道"
# 记成 1——那会让 stride 少一半，解出来整幅错位。引擎只出 6 = RGBA，其余三种是为
# 自检的往返覆盖而支持的）
_CHANNELS = {0: 1, 2: 3, 4: 2, 6: 4}
_FILTER_NAME = {0: "None", 1: "Sub", 2: "Up", 3: "Average", 4: "Paeth"}


class RegressError(RuntimeError):
    """可预期的失败（前置不满足 / 构建失败 / 恢复现场失败）。main 统一转退出码 1。"""


# ─────────────────────────────────────────────────────────────────────────────
# 1. PNG 读图（stdlib）
#
# 为什么自己写：AGENTS 工具语言纪律「留在 Python 的工具只准 stdlib-only」，而判据要
# 回答的是「差几个像素、差多少 LSB、差在哪」——只读 IHDR 拿不到像素。
# `tools/qa_scenes.py` 里那个自检解码器**故意**只支持 filter 0，这里不能复用：真实截图
# 的 libpng 自适应过滤根本不出 filter 0（1280×720 实测分布 {1:29, 2:4, 3:228, 4:459}），
# 只支持 0 的读图器对真实输入直接失效。
# ─────────────────────────────────────────────────────────────────────────────


@dataclasses.dataclass(frozen=True)
class Png:
    """解码后的紧凑像素缓冲（行距 = width × channels，无 filter 字节）。"""

    width: int
    height: int
    channels: int
    pixels: bytes
    filter_hist: tuple[tuple[int, int], ...]  # 诊断：各 filter 类型出现的行数

    @property
    def stride(self) -> int:
        return self.width * self.channels


class PngError(RuntimeError):
    """PNG 结构/数据不合法（截断、CRC 不符、不支持的形态）。"""


def _chunks(data: bytes):
    """逐 chunk 产出 (tag, payload)，**逐个验 CRC**。

    CRC 不是洁癖：截图是引擎写盘产物，写一半被杀 = 尾部 IDAT 截断。不验 CRC 的话，
    截断文件往往仍能 zlib 解出前若干行，于是"逐位比对"会拿半张图去比并判"相同"。
    """
    if not data.startswith(PNG_SIG):
        raise PngError("不是 PNG（签名不符）")
    i = 8
    while i + 8 <= len(data):
        ln = int.from_bytes(data[i:i + 4], "big")
        tag = data[i + 4:i + 8]
        if i + 12 + ln > len(data):
            raise PngError(f"chunk {tag[:4]!r} 声明 {ln} 字节但文件只剩 "
                           f"{max(0, len(data) - i - 8)}（写盘未完成 / 文件截断）")
        payload = data[i + 8:i + 8 + ln]
        want = int.from_bytes(data[i + 8 + ln:i + 12 + ln], "big")
        if zlib.crc32(tag + payload) & 0xFFFFFFFF != want:
            raise PngError(f"chunk {tag[:4]!r} CRC 不符（文件损坏）")
        yield tag.decode("latin1"), payload
        i += 12 + ln
        if tag == b"IEND":
            return


def png_decode_bytes(data: bytes) -> Png:
    """解 8bit 非隔行 PNG（color type 0/2/4/6），支持全部 5 种行过滤器。

    形态限制一律 **raise 而不是降级**：静默按 RGBA 解灰度图 = 通道错位 = 差异形态全错，
    那比直接失败坏得多（判据工具给出错误的"差在哪"比不给答案更害人）。
    """
    ihdr: bytes | None = None
    idat = bytearray()
    for tag, payload in _chunks(data):
        if tag == "IHDR":
            if ihdr is not None:
                raise PngError("多个 IHDR")
            ihdr = payload
        elif tag == "IDAT":
            idat += payload
    if ihdr is None:
        raise PngError("缺 IHDR")
    if not idat:
        raise PngError("缺 IDAT")
    w, h, depth, ctype, _comp, filt, interlace = struct.unpack(">IIBBBBB", ihdr[:13])
    if depth != 8:
        raise PngError(f"位深 {depth} 不支持（引擎经 libpng 简单 API 强制 8bit RGBA，"
                       f"见 kdx/image_codec_impl.cppm）")
    if interlace:
        raise PngError("隔行（Adam7）不支持")
    if filt != 0:
        raise PngError(f"filter method {filt} 不支持")
    if ctype not in _CHANNELS:
        raise PngError(f"color type {ctype} 不支持")
    nch = _CHANNELS[ctype]
    stride = w * nch
    raw = zlib.decompress(bytes(idat))
    need = h * (stride + 1)
    if len(raw) < need:
        raise PngError(f"IDAT 解压得 {len(raw)} 字节，按 {w}x{h}×{nch}ch 需要 {need}")

    out = bytearray(h * stride)
    prev = bytearray(stride)
    hist: dict[int, int] = {}
    pos = 0
    for y in range(h):
        f = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if f not in _FILTER_NAME:
            raise PngError(f"行 {y} filter {f} 非法")
        hist[f] = hist.get(f, 0) + 1
        if f == 0:
            pass
        elif f == 1:  # Sub: + 左
            for x in range(nch, stride):
                line[x] = (line[x] + line[x - nch]) & 0xFF
        elif f == 2:  # Up: + 上
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 0xFF
        elif f == 3:  # Average: + (左+上)>>1
            for x in range(stride):
                a = line[x - nch] if x >= nch else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 0xFF
        else:  # Paeth
            for x in range(stride):
                a = line[x - nch] if x >= nch else 0
                b = prev[x]
                c = prev[x - nch] if x >= nch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pred) & 0xFF
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return Png(w, h, nch, bytes(out), tuple(sorted(hist.items())))


def png_decode_file(path: Path) -> Png:
    try:
        return png_decode_bytes(path.read_bytes())
    except PngError as exc:
        raise PngError(f"{rel(path)}: {exc}") from None


def png_encode(w: int, h: int, nch: int, pixels: bytes, filt: int) -> bytes:
    """按**指定** filter 编码（只为自检的往返覆盖 5 条分支而存在，不是通用编码器）。

    自检为什么不能只测解码器：解码器与"再编码一遍"若共享同一个错误理解（比如 bpp 取错），
    往返照样通过。所以往返之外另有两条独立判据：① 与 PNG 规范的过滤器定义逐字对照写的
    编码器；② 真实截图的 filter 分布必须覆盖到非平凡分支（见 selftest）。
    """
    stride = w * nch
    rows = bytearray()
    for y in range(h):
        cur = pixels[y * stride:(y + 1) * stride]
        prev = pixels[(y - 1) * stride:y * stride] if y else bytes(stride)
        out = bytearray(cur)
        if filt == 1:
            for x in range(stride - 1, nch - 1, -1):
                out[x] = (cur[x] - cur[x - nch]) & 0xFF
        elif filt == 2:
            for x in range(stride):
                out[x] = (cur[x] - prev[x]) & 0xFF
        elif filt == 3:
            for x in range(stride):
                a = cur[x - nch] if x >= nch else 0
                out[x] = (cur[x] - ((a + prev[x]) >> 1)) & 0xFF
        elif filt == 4:
            for x in range(stride - 1, -1, -1):
                a = cur[x - nch] if x >= nch else 0
                b = prev[x]
                c = prev[x - nch] if x >= nch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                out[x] = (cur[x] - pred) & 0xFF
        rows += bytes([filt]) + bytes(out)

    def chunk(tag: bytes, payload: bytes) -> bytes:
        return (struct.pack(">I", len(payload)) + tag + payload
                + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))

    ctype = {1: 0, 2: 4, 3: 2, 4: 6}[nch]
    body = struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0)
    return (PNG_SIG + chunk(b"IHDR", body) + chunk(b"IDAT", zlib.compress(bytes(rows), 6))
            + chunk(b"IEND", b""))


# ─────────────────────────────────────────────────────────────────────────────
# 2. 差异度量（**逐位面：只报不判**；放行 2026-11-17 起归 §2a 的 SSIM）
# ─────────────────────────────────────────────────────────────────────────────


@dataclasses.dataclass(frozen=True)
class Diff:
    pixels: int          # 有差异的像素数（任一通道不同即算）
    max_lsb: int         # 单通道最大绝对差
    bbox: tuple[int, int, int, int] | None
    samples: tuple[tuple[int, int], ...]  # 前几个差异像素坐标

    def __str__(self) -> str:
        if self.pixels == 0:
            return "0 像素差异"
        box = (f" @ bbox {self.bbox[0]},{self.bbox[1]}–{self.bbox[2]},{self.bbox[3]}"
               if self.bbox else "")
        where = "、".join(f"({x},{y})" for x, y in self.samples[:4])
        return (f"{self.pixels} 像素差异 / 最大 {self.max_lsb} LSB{box}"
                + (f"，样本 {where}" if where else ""))


def diff_pixels(a: Png, b: Png) -> Diff:
    """逐像素逐通道比对。形态不同直接算"整幅不同"（尺寸/通道变了不是"差异小"）。"""
    if (a.width, a.height, a.channels) != (b.width, b.height, b.channels):
        return Diff(-1, -1, None, ())
    stride = a.stride
    count = 0
    maxd = 0
    minx = miny = 1 << 30
    maxx = maxy = -1
    samples: list[tuple[int, int]] = []
    nch = a.channels
    for y in range(a.height):
        ra = a.pixels[y * stride:(y + 1) * stride]
        rb = b.pixels[y * stride:(y + 1) * stride]
        if ra == rb:  # 行级早退：真实差异通常只落在少数几行
            continue
        for x in range(a.width):
            i = x * nch
            ca, cb = ra[i:i + nch], rb[i:i + nch]
            if ca == cb:
                continue
            count += 1
            maxd = max(maxd, max(abs(p - q) for p, q in zip(ca, cb)))
            minx, miny = min(minx, x), min(miny, y)
            maxx, maxy = max(maxx, x), max(maxy, y)
            if len(samples) < 8:
                samples.append((x, y))
    return Diff(count, maxd, None if count == 0 else (minx, miny, maxx, maxy), tuple(samples))


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for blk in iter(lambda: f.read(1 << 20), b""):
            h.update(blk)
    return h.hexdigest()


def pixel_sha256(img: Png) -> str:
    """像素内容哈希（与文件哈希**不是一回事**）。

    两个都要报：文档里的红线（`fdece9d0…`）是**文件** sha256，而真正判"画面变没变"的
    是像素。两者不一致只有一种解释——PNG 编码本身变了（libpng 版本 / chunk 集合），
    画面没变。这个区分本身就是本工具要给的归因之一。
    """
    h = hashlib.sha256()
    h.update(f"{img.width}x{img.height}x{img.channels}".encode())
    h.update(img.pixels)
    return h.hexdigest()


def rel(path: Path) -> str:
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


# ─────────────────────────────────────────────────────────────────────────────
# 2a. 比对算子 = `imgqa ssim`（**放行判据**；2026-11-17 起）
#
# 缝：逐位面（上面 §2：几像素 / 多少 LSB / 差在哪）只用于**归因与旁证**；放行与拦截由这里的
# SSIM 决定。SSIM 本体住在 `tools/imgqa/ssim_metric.cpp`（C++ + OpenCV，可被合成靶闭式自检），
# Python 这里只做**装载与判决**——不在脚本里重写第二份实现：两份实现迟早漂成两个判据，而这条
# 判据现在背着门禁（口径 → `tools/imgqa/ssim.cpp` 头注释与 `data/judgments.lua`）。
# ─────────────────────────────────────────────────────────────────────────────


def ssim_pair(a: Path, b: Path, tag: str, bar: float = SSIM_GATE_MIN) -> float:
    """一对图 → SSIM（判定用的数**只**从这里来）。读数与判决落 `OUT/ssim_<tag>.json` + imgqa 台账。

    `imgqa ssim` 的退出码：0 = PASS、1 = FAIL（两者**都带一个合法的数**）、其余 = 工具报错
    （两侧域不同 / extent 不同 / 参数非法）。报错一律转成 RegressError 的干净 FAIL：那既不是
    「通过」也不是「差异大」，把它读成任何一个都是谎（同 imgqa「量不出既不是 0.0 也不是 1.0」）。
    """
    if not IMGQA.exists():
        raise RegressError(f"比对算子不在场：{rel(IMGQA)} 不存在 ⟹ 先 `just tools-check`；"
                           "没有量具时判据不许自称通过（把 SKIP 当绿是这个项目反复抓的病）")
    OUT.mkdir(parents=True, exist_ok=True)
    js = OUT / f"ssim_{tag}.json"
    r = subprocess.run([str(IMGQA), "ssim", "--a", str(a), "--b", str(b),
                        "--min", f"{bar:.10f}", "--json", str(js)],
                       capture_output=True, text=True)
    if r.returncode not in (0, 1):
        raise RegressError(f"imgqa ssim 报错（rc={r.returncode}）："
                           f"{(r.stderr or r.stdout).strip()[:240]}")
    try:
        v = json.loads(js.read_text(encoding="utf-8"))["ssim"]
    except (OSError, ValueError, KeyError) as exc:
        raise RegressError(f"读不到 {rel(js)} 里的 SSIM：{exc}") from None
    if v is None:
        raise RegressError(f"{rel(a)} ↔ {rel(b)}：SSIM **无定义**（没有合格格子 = 没有读数；它既"
                           "不是「相同」也不是「不同」）——剔除计数见 " + rel(js) + " 的 coverage")
    return float(v)


def _sha_reps(shots: list[Shot]) -> dict[str, Shot]:
    """每个文件哈希留一个代表（同哈希 = 同文件 = 同像素，见判据 4，不必重复解码）。"""
    reps: dict[str, Shot] = {}
    for s in shots:
        reps.setdefault(s.sha, s)
    return reps


def ssim_worst(a: list[Shot], b: list[Shot] | None, tag: str,
               bar: float = SSIM_GATE_MIN) -> tuple[float, int]:
    """不同哈希的代表两两求 SSIM，取**最小**（最不像的那一对 = 判据读的那个数）。

    `b is None` = 同侧内部两两 = **同构建地板**。没有可比对（该侧只有一种哈希）时返回
    「1.0 / 0 对」：那是「同一张文件」的平凡 1.0（判据 4），调用方要按「地板没采到样本」解读，
    不许读成「地板很好」。
    """
    ra = _sha_reps(a)
    rb = ra if b is None else _sha_reps(b)
    pairs: list[tuple[Shot, Shot]] = []
    ia, ib = list(ra.values()), list(rb.values())
    for i, x in enumerate(ia):
        for j, y in enumerate(ib):
            if b is None and j <= i:
                continue  # 同侧只取 i<j（单哈希时不给自反对）
            if x.sha == y.sha:
                continue  # 同一张文件 ⟹ SSIM 恒 1.0，测它是白付解码开销
            pairs.append((x, y))
    if not pairs:
        return 1.0, 0
    worst = 1.0
    for k, (x, y) in enumerate(pairs):
        worst = min(worst, ssim_pair(x.path, y.path, f"{tag}_{k}", bar))
    return worst, len(pairs)


# ─────────────────────────────────────────────────────────────────────────────
# 2b. 钳位自检与亮度分位（债-141 工作包 2 · 2026-10-27）——「这张图到底有没有分辨力」
#
# **要防的东西**（`docs/还债总账.md` 债-141 / `git:docs/债140_跨驱动与上游取证.md` §8.1）：
# 2026-10-21 的 env faces 回落 SH 漏乘 (2/size)² 立体角归一（×6.5e4）+ sRGB 当线性，让
# **出厂画面整帧钳到白**，而 `smoke` / `test` / `regress` 全绿了 8 天。失效的不是比对算子
# （逐位仍是红线），而是**被比的图**：钳到 255 之后任何上游差异都显示不出来，于是
# "两档逐位相同"读起来像"两档等价"。本节因此只做一件事：**先问图有没有分辨力**，
# 再谈位比/统计——顺序反了就是假绿。
#
# 为什么阈值粗到 10% / 50%：它守的是「整帧钳位」这一种形态，不是「局部过曝」（后者归
# imgqa 的区域归因判据，那里有几何给区域）。交付地板实测（2026-10-27，8060S/RADV
# STRIX_HALO，默认交付档）纯白 0.000% / 纯黑 0.088% ⟹ 白侧实测为零（离 10% 阈值无限远）、
# 黑侧余量 568×，**没有灰区可讨价还价**；把阈值调细才是会被谈掉的那种判据。
#
# 这里是**共享实现**（单一来源）：`tools/smoke.py` 的出图自检、本工具的 ab/floor/burst
# 三条子命令吃的是同一对阈值与同一个算子——两处各写一遍迟早漂成两个判据（债-64 那个病）。
# ─────────────────────────────────────────────────────────────────────────────

CLAMP_WHITE_MAX = 0.10  # 纯白占比 ≥ 10% ⟹ 零分辨力（一切档 FAIL）
CLAMP_BLACK_MAX = 0.50  # 纯黑占比 ≥ 50% ⟹ 零分辨力（黑侧只在交付帧档 FAIL，射程见 clamp_state）
LUMA_COEFFS = (0.2126, 0.7152, 0.0722)  # Rec.709（三系数和恰为 1 ⟹ 纯白图 p50 必为 255.0）


def clamp_stats(png: Png) -> tuple[float, float]:
    """纯白 / 纯黑像素占比（**逐像素**：纯白 = R=G=B=255，纯黑 = R=G=B=0）。

    边界语义钉在「恰好 255 / 恰好 0」：254 不算钳白、1 不算钳黑（selftest 有全 254 与全 1
    两条反向用例）。为什么不用「亮度 ≥ 250」这类近似阈值：钳位是**截断**的产物（线性值超过
    1.0 被写到 255），只有恰 255 才是「这里的信息已经丢了」的证据；近似阈值会把一张只是很亮
    的图误判成零分辨力，而误杀一次就有人来要豁免（零容差红线最怕的就是豁免清单）。

    Alpha 不参与（只取前三个通道）：截图的 A 恒 255，而「白/黑」是颜色事实不是混合事实。
    实现用按位与/或而不是逐像素 if：三字节 AND 后仍为 255 ⟺ 三者都是 255；OR 后为 0 ⟺
    三者都是 0。语义与逐像素比较完全相同，1280×720 实测 0.05s（比解码本身便宜一个量级）。
    """
    nch = png.channels
    if nch < 3:
        raise PngError(f"钳位自检需要 RGB 通道（实得 {nch} 通道 = 灰度形态）")
    px = png.pixels
    r, g, b = px[0::nch], px[1::nch], px[2::nch]
    n = len(r)
    if n == 0:
        # 空图上的占比判据恒真（0 ≥ 阈值 为假 ⟹ "有分辨力"），正是 skill 里那条
        # 「对空集合的断言要加前提守卫」，这里直接响。
        raise PngError("钳位自检拿到 0 像素的图")
    white = bytes(x & y & z for x, y, z in zip(r, g, b)).count(255)
    black = bytes(x | y | z for x, y, z in zip(r, g, b)).count(0)
    return white / n, black / n


CLAMP_OK = "ok"             # 两侧都在阈值内
CLAMP_WARN = "warn"         # 黑侧越界但本档不判（诊断/靶档专属，仍然出声）
CLAMP_CLAMPED = "clamped"   # 零分辨力 ⟹ 位比/统计判据作废


def clamp_state(white: float, black: float, *,
                judge_black: bool = True) -> tuple[str, str]:
    """钳位判定的**本体**（吃统计量，不吃图）——smoke 与本工具共用同一个阈值口径。

    返回 (状态, 说明)，状态 ∈ {`CLAMP_OK`, `CLAMP_WARN`, `CLAMP_CLAMPED`}。白侧对**一切档**
    生效；黑侧由 `judge_black` 管（False = 越界只出声、不判红）。

    🔴 **为什么不对称**（2026-10-27 本机 8060S / RADV STRIX_HALO 逐条实测 **15 条档** =
    13 条既有档 + 2 条故意造钳位的对照臂；读数逐条抄在下面，本批日志未入库）：
      · **白侧无一误报**：13 条既有档的纯白占比**全是 0.000%**（交付帧、`exposure=2.0` 臂、
        1600×900 档、gbuf 直读 0-4 五通道、`qa/configs` 五个靶配置 = ssr_rig/analytic/
        blend_lit/blend_sort/nm_rig）。两条对照臂
        `scene:exposure=1000` ⟹ **91.592%**、`scene:environment.intensity=1000` ⟹
        **32.364%**——债-141 的案发形态就是**钳白**，所以白侧必须一切档 FAIL。
      · **黑侧大片纯黑在非交付帧上是设计态**，一律判红会**误杀 6 条既有档**：
        gbuf 直读 2/4 通道 99.94% / 99.995%（那两个 G-buffer 通道本来就几乎空）、
        0/3 通道 65.7%（天空背景 = 没有几何）、`qa/configs/ssr_rig` **93.6%**
        （Justfile `ssr-target` 的靶，其负对照**要求全黑**——「SSR 关时凸包内必须全黑」）、
        `qa/configs/analytic` 62.0%。护栏反过来咬自己人时，唯一的绕行办法就是手改配置
        副本，而那正是 `tools/smoke.py` 立项目标里点名要消灭的双源。
      · 黑侧**仍然每次都出声**（`CLAMP_WARN`），因为「黑屏」也是真事故形态——只是它只在
        交付帧那一档才有资格 FAIL（交付帧实测地板纯黑 0.088%，余量 >500×）。
    `judge_black` 由调用方给：smoke 传「本档是不是出厂交付档」（与曝光带同一个判据），
    regress 的 ab/floor/burst 恒传 True（它没有靶配置入口，`--set` 只开门不改构图）。
    """
    if white >= CLAMP_WHITE_MAX:
        return CLAMP_CLAMPED, (f"纯白 {white * 100:.3f}% ≥ {CLAMP_WHITE_MAX * 100:.0f}% "
                               "（整帧钳到白：任何上游差异都显示不出来）")
    if black >= CLAMP_BLACK_MAX:
        if judge_black:
            return CLAMP_CLAMPED, (f"纯黑 {black * 100:.3f}% ≥ "
                                   f"{CLAMP_BLACK_MAX * 100:.0f}% （整帧钳到黑：同上）")
        return CLAMP_WARN, (f"⚠ 纯黑 {black * 100:.3f}% 已过 {CLAMP_BLACK_MAX * 100:.0f}% 阈值，"
                            "但本档不是交付帧 ⟹ 只出声不判（合成靶/诊断直读的大片纯黑是设计态，"
                            "理由见 regress.clamp_state）")
    return CLAMP_OK, (f"纯白 {white * 100:.3f}% / 纯黑 {black * 100:.3f}% "
                      f"（阈值 {CLAMP_WHITE_MAX * 100:.0f}% / {CLAMP_BLACK_MAX * 100:.0f}%）")


def clamp_verdict(white: float, black: float, *,
                  judge_black: bool = True) -> tuple[bool, str]:
    """`clamp_state` 的两值包装（True = 有分辨力）。要分「越界但没判」用 clamp_state。"""
    state, note = clamp_state(white, black, judge_black=judge_black)
    return state != CLAMP_CLAMPED, note



def resolvable(png: Png) -> tuple[bool, str]:
    """这张图有没有分辨力（钳位帧 = 没有）。判据的判据，先问它再问位比。"""
    return clamp_verdict(*clamp_stats(png))


def luma_percentiles(png: Png, ps: tuple[float, ...] = (0.50, 0.95)) -> tuple[float, ...]:
    """Rec.709 亮度（**sRGB 字节域**，不做反伽马）的分位数。

    口径与 2026-10-27 立曝光带时用的探针逐字同式（最近秩法，索引 = round(p·(n−1))，
    见 selftest 的 ramp 用例）——换分位定义 = 换数 = 带失效，所以定义写在这里而不是
    散在调用方。字节域而不是线性域是有意的：这条判据守的是「交付图是不是过曝」，而
    钳位与人眼都发生在字节域（线性域求统计 → skill `kdx-verify` §imgqa 的第 ② 条约束
    管的是**闭式解对拍**，与这里的「亮成一片了吗」不是一回事）。
    """
    nch = png.channels
    if nch < 3:
        raise PngError(f"亮度分位需要 RGB 通道（实得 {nch} 通道 = 灰度形态）")
    px = png.pixels
    cr, cg, cb = LUMA_COEFFS
    lum = sorted(cr * x + cg * y + cb * z
                 for x, y, z in zip(px[0::nch], px[1::nch], px[2::nch]))
    n = len(lum)
    if n == 0:
        raise PngError("亮度分位拿到 0 像素的图")
    return tuple(lum[min(n - 1, int(round(p * (n - 1))))] for p in ps)


# 钳位读数按**文件 sha256** 记忆：判据 4（文件哈希相等 ⟹ 像素相等）保证同哈希必然同图，
# 而 floor/ab/burst 的多次运行常常是同一张图跑 N 遍（burst 连拍 32 帧实测 1–2 种哈希）。
# 缓存只省解码，**不省出声**——每帧各自打印自己的判定（读的是同一份事实）。
_CLAMP_MEMO: dict[str, tuple[float, float]] = {}


def clamp_gate(shots: list[Shot], bad: list[str]) -> None:
    """对一批截图逐张做钳位自检；零分辨力的那张把 `tag#index` 追加进 bad（不抛异常）。

    必须在**位比之前**跑：钳位帧上位比大概率是"相同"，先比完再问分辨力就会被读成已验。
    """
    for s in shots:
        if s.sha not in _CLAMP_MEMO:
            try:
                _CLAMP_MEMO[s.sha] = clamp_stats(s.img())
            except PngError as exc:
                # 读不到像素 = 这张图连"能不能被比"都问不了。走 RegressError 的干净 FAIL
                # （裸 traceback 会把"哪一张、为什么"淹在栈里，而 capture 已经把它复制进
                # build/kdx/.regress/ 了，日志与 PNG 都在原地可查）。
                raise RegressError(f"[{s.tag}#{s.index}] 钳位自检读不到像素：{exc}"
                                   "——截图坏掉时位比同样不许跑（文件在 "
                                   f"{rel(s.path)}）") from None
        ok, note = clamp_verdict(*_CLAMP_MEMO[s.sha])
        print(f"[regress] 钳位自检 {s.tag}#{s.index}: {note}" + ("" if ok else "  🔴"))
        if not ok:
            bad.append(f"{s.tag}#{s.index}")


def clamp_finish(bad: list[str], rc: int) -> int:
    """钳位帧 ⟹ 无论位比结论如何都 FAIL（`rc` 是位比自己的结论）。"""
    if not bad:
        return rc
    print(f"[regress] 🔴 **零分辨力（钳位）**：{'、'.join(bad)}"
          " —— 这些帧上「位比 / 统计判据」全部作废")
    print("[regress]   逐位相同在钳位帧上是**假绿**（债-141：出厂全白 8 天而 smoke/test/"
          "regress 全绿，栽的就是「白屏帧上比 sha1」）。先修曝光，再谈对比。")
    return 1


# ─────────────────────────────────────────────────────────────────────────────
# 3. 量具自检（判据工具自己要有自检 —— skill kdx-test-discipline 同一条纪律）
# ─────────────────────────────────────────────────────────────────────────────


def _lcg(seed: int):
    """确定性伪随机（写死种子；不用 random 全局态，也不用墙钟）。"""
    while True:
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        yield seed >> 8


def selftest(quiet: bool = False) -> None:
    """跑不完就不许跑判据：读图器错一个字节，后面所有"逐位相同"都是假的。"""
    checks: list[str] = []

    def ok(cond: bool, what: str) -> None:
        if not cond:
            raise RegressError(f"自检失败：{what}")
        checks.append(what)

    # ① 编解码往返：5 种 filter × 4 种通道数，含全 0 / 全 255 边界行
    for nch in (1, 2, 3, 4):
        rnd = _lcg(0xC0FFEE + nch)
        w, h = 37, 11  # 故意取非整除宽度，逼出 stride/bpp 的 off-by-one
        px = bytes(next(rnd) & 0xFF for _ in range(w * h * nch))
        for filt in range(5):
            back = png_decode_bytes(png_encode(w, h, nch, px, filt))
            ok(back.width == w and back.height == h and back.channels == nch,
               f"往返 {nch}ch/{_FILTER_NAME[filt]} 尺寸")
            ok(back.pixels == px, f"往返 {nch}ch/{_FILTER_NAME[filt]} 像素")
    # ② 常量图（Paeth 预测器在 a==b==c 时的退化分支）
    w, h, nch = 16, 6, 4
    flat = bytes([128]) * (w * h * nch)
    for filt in range(5):
        ok(png_decode_bytes(png_encode(w, h, nch, flat, filt)).pixels == flat,
           f"常量图往返 {_FILTER_NAME[filt]}")
    # ③ 反向用例：改一个字节 → 差异必须恰好是 1 像素且位置正确
    src = bytes(next(_lcg(7)) & 0xFF for _ in range(w * h * nch))
    bad = bytearray(src)
    tx, ty = 5, 3
    off = (ty * w + tx) * nch
    bad[off] ^= 0xFF
    d = diff_pixels(png_decode_bytes(png_encode(w, h, nch, src, 4)),
                    png_decode_bytes(png_encode(w, h, nch, bytes(bad), 4)))
    ok(d.pixels == 1 and d.bbox == (tx, ty, tx, ty) and d.max_lsb > 0,
       f"单像素反向用例（实得 {d}）")
    ok(diff_pixels(png_decode_bytes(png_encode(w, h, nch, src, 3)),
                   png_decode_bytes(png_encode(w, h, nch, src, 3))).pixels == 0,
       "相同图差异为 0")
    # ④ 损坏必须出声：截断与 CRC 篡改都不许被当成"一张正常的图"
    whole = png_encode(w, h, nch, src, 4)
    for name, broken in (("截断", whole[: len(whole) // 2]),
                         ("CRC 篡改", whole[:-14] + bytes([whole[-14] ^ 0xFF]) + whole[-13:])):
        try:
            png_decode_bytes(broken)
        except PngError:
            checks.append(f"{name}的 PNG 被拒绝")
        else:
            raise RegressError(f"自检失败：{name}的 PNG 竟然解出来了")
    # ⑤ 真实截图（有就跑）：非平凡 filter 分支必须在真实输入上被覆盖过
    real = sorted((BUILD_KDX / "screenshots").glob("*.png"), key=lambda p: p.stat().st_mtime,
                  reverse=True) if (BUILD_KDX / "screenshots").is_dir() else []
    if real:
        img = png_decode_file(real[0])
        kinds = {f for f, _ in img.filter_hist}
        ok(img.width > 0 and len(img.pixels) == img.stride * img.height,
           f"真实截图可解（{real[0].name} {img.width}x{img.height}）")
        ok(len(kinds - {0}) >= 2,
           f"真实截图 filter 分布覆盖非平凡分支（实得 {img.filter_hist}）")
        again = png_decode_bytes(png_encode(img.width, img.height, img.channels, img.pixels, 0))
        ok(again.pixels == img.pixels, "真实截图重编码往返逐位相同")
        checks.append(f"真实截图 filter 分布 {dict(img.filter_hist)}")
        # 钳位/亮度在自检里**只报不判**（自检管量具坏没坏，不管这张图亮不亮——判定在
        # ab/floor/burst 的 clamp_gate 与 smoke 的 image_verdict，那里才是要出声的地方）
        wf, bf = clamp_stats(img)
        rp50, rp95 = luma_percentiles(img)
        checks.append(f"真实截图 {real[0].name}：纯白 {wf * 100:.3f}% 纯黑 {bf * 100:.3f}% "
                      f"p50={rp50:.1f} p95={rp95:.1f}（只报读数）")
    else:
        checks.append("真实截图：无（跳过；跑过 just shot 后会自动纳入自检）")

    # ⑥ 钳位自检与亮度分位（债-141 工作包 2）：**判据的判据自己也要有自检**。
    #    五个方向各钉一遍，缺一条就是给后来人留"改坏它也没人出声"的口子：
    #      · 阳性锚点：全白 / 全黑必须响（不响 = 债-141 那个原病根本没修掉）
    #      · 反向用例：渐变（含 0 与 255 两端各 1/256 像素）必须不响——少量纯白像素不是钳位
    #      · 边界语义：全 254 / 全 1 必须不响——钉住「恰好 255 / 恰好 0 才算钳位」
    #      · 阈值本体：白占比 0.09 不响、0.10 响——钉住 `>=` 而不是 `>`（弱化变异抓这条）
    #      · 案发档：92% 纯白必须响——阈值宽度绑**实机读数**（91.592%），不绑抽象边界
    #    变异红线：把 CLAMP_WHITE_MAX 调大（0.99）→ **0.10 边界用例与 92% 案发档用例**红
    #    （注意：全白 100% 那条**不会**红，1.0 ≥ 0.99 照样成立——所以阈值宽度必须由边界与
    #    案发档两条钉，别指望全白那条）；把 `>=` 改成 `>` → 0.10 边界用例红；
    #    把 clamp_stats 的 `&`/`|` 写反 → **「单通道 255 / 单通道 0」两条语义用例**红。
    #    ⚠ 这里曾写「全白或全黑用例红」——主 agent 2026-10-27 实测**该声明不成立**：
    #    全白图在 `|` 语义下照样响、全黑在 `&` 语义下照样响，写反后全部既有用例全绿
    #    （交付帧 e2e 也只把白占比从 0.000% 推到 4.333%，仍在阈值内）。AND/OR 语义只有
    #    下面两条单通道用例守；删掉它们 = 把「三通道都饱和才算钳白」退回约定。
    #    LUMA_COEFFS 改错（和 ≠ 1）→ 全白图的分位断言红。
    def _flat(v: int, w: int = 8, h: int = 4, nch: int = 4) -> Png:
        return Png(w, h, nch, bytes([v]) * (w * h * nch), ())

    def _solid(rgb: tuple[int, int, int], w: int = 8, h: int = 4) -> Png:
        px = bytes([rgb[0], rgb[1], rgb[2], 255]) * (w * h)
        return Png(w, h, 4, px, ())

    def _ramp(w: int = 256, h: int = 2, nch: int = 4) -> Png:
        """0..255 的横向渐变（每行一遍，共 w×h 像素）：含纯白与纯黑各 1/256。"""
        row = bytes(v for x in range(w) for v in (x, x, x, 255))
        return Png(w, h, nch, row * h, ())

    for name, png, want in (("全白", _flat(255), False), ("全黑", _flat(0), False),
                            ("渐变（含 0/255 两端）", _ramp(), True),
                            ("全 254（近白不钳）", _flat(254), True),
                            ("全 1（近黑不钳）", _flat(1), True),
                            # 单通道饱和不是钳位：钳位 = 三通道**都**截断（AND/OR 语义本体）。
                            # 这两条是 `&`/`|` 写反变异的唯一守方（声明见上方变异红线）。
                            ("R=255 而 GB=128（单通道饱和不钳）", _solid((255, 128, 128)), True),
                            ("R=1 而 GB=0（单通道非零不钳黑）", _solid((1, 0, 0)), True)):
        got, note = resolvable(png)
        ok(got is want, f"钳位自检 {name}：期望{'不响' if want else '响'}，实得 {note}")
    # 阈值本体（对称判据的每一半边各一条：白半边在这里钉，黑半边由全黑 + 全 1 两条钉）
    for nwhite, want in ((9, True), (10, False)):  # 10×10 = 100 像素 ⟹ 0.09 / 0.10
        px = bytearray(b"\x80\x80\x80\xff" * 100)
        for i in range(nwhite):
            px[i * 4:i * 4 + 3] = b"\xff\xff\xff"
        got, note = resolvable(Png(10, 10, 4, bytes(px), ()))
        ok(got is want, f"白占比 {nwhite / 100:.2f} 相对阈值 0.10：期望{'不响' if want else '响'}，"
                        f"实得 {note}")
    # 案发形态实测档（**不是**抽象边界）：2026-10-27 实机 `--set scene:exposure=1000` 的
    # 交付帧纯白 **91.592%**（日志 /tmp/opencode/wp2/C5a_clamp_exposure1000.log）。为什么
    # 光有"全白 100%"不够：把阈值调成 0.99 时全白用例**照样绿**（1.0 ≥ 0.99），而真实过曝
    # 帧从来不是字面 100%——这条把阈值钉到"必须远低于案发档"，0.99 那种放宽会红在这里。
    px = bytearray(b"\x80\x80\x80\xff" * 1000)
    for i in range(920):  # 92% 纯白 + 8% 中灰
        px[i * 4:i * 4 + 3] = b"\xff\xff\xff"
    got, note = resolvable(Png(1000, 1, 4, bytes(px), ()))
    ok(not got, f"92% 纯白（案发形态实测档 91.592%）必须响，实得 {note}")
    # 三态与射程（黑侧的 judge_black 半边在这里钉死，smoke 只是传参方）：白侧越界**永远**
    # clamped（judge_black 改不动它），黑侧越界在 judge_black=False 时降为 warn 而不是消失。
    ok(clamp_state(0.0, 0.9)[0] == CLAMP_CLAMPED, "交付档：纯黑 90% 必须 clamped")
    ok(clamp_state(0.0, 0.9, judge_black=False)[0] == CLAMP_WARN,
       "非交付档：纯黑 90% 必须降为 warn（出声不判），不是 ok")
    ok(clamp_state(0.9, 0.9, judge_black=False)[0] == CLAMP_CLAMPED,
       "白侧不受 judge_black 管辖：纯白 90% 在非交付档照样 clamped")
    ok(clamp_state(0.0, 0.001)[0] == CLAMP_OK, "交付地板（纯黑 0.1%）必须 ok")
    # clamp_gate 的失败面：坏 PNG（写盘截断）必须转成 RegressError 的**干净 FAIL**，不是裸
    # traceback——"哪一张、为什么"要留在输出里（反向用例：坏文件不许被当成"没触发"）。
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        broken = Path(d) / "broken.png"
        whole2 = png_encode(4, 4, 4, bytes(64), 0)
        broken.write_bytes(whole2[: len(whole2) // 2])
        try:
            clamp_gate([Shot("selftest", 0, broken, "deadbeef", 0, 0, 0.0)], [])
        except RegressError as err:
            checks.append(f"clamp_gate 把坏 PNG 转成干净 FAIL（{str(err)[:46]}…）")
        else:
            raise RegressError("自检失败：截断的 PNG 竟然没让 clamp_gate 出声")
    # Alpha 不参与：A=0 的纯白像素照样算钳白（截图 A 恒 255，写反了不会被真实输入抓到）
    ok(not resolvable(Png(4, 4, 4, bytes([255, 255, 255, 0]) * 16, ()))[0],
       "A=0 的纯白像素仍算钳白（alpha 不参与）")
    # 灰度形态必须响，而不是"按 RGB 猜一个通道数"去解（形态不支持一律 raise，见 §1 的纪律）
    try:
        clamp_stats(Png(4, 4, 1, bytes(16), ()))
    except PngError:
        checks.append("灰度图做钳位自检被拒绝（不降级）")
    else:
        raise RegressError("自检失败：灰度图竟然能做钳位自检")
    # 亮度分位：系数和为 1 ⟹ 纯白/纯黑图的分位数是**闭式**的 255.0 / 0.0（不抄实现）。
    # 容差 1e-6 只给浮点结合律（0.2126·255 + 0.7152·255 + 0.0722·255 在 float64 下是
    # 254.99999999999997），系数写错任一项都会差 ≥0.1，量级差五个数量级。
    ok(all(abs(v - 255.0) < 1e-6 for v in luma_percentiles(_flat(255), (0.01, 0.50, 0.95, 0.99))),
       "全白图的分位必须为 255.0（Rec.709 三系数和 = 1 的闭式自证）")
    ok(luma_percentiles(_flat(0)) == (0.0, 0.0), "全黑图的分位必须恰为 0.0")
    p50, p95 = luma_percentiles(_ramp())
    ok(126.0 <= p50 <= 129.0 and 240.0 <= p95 <= 244.0,
       f"0..255 渐变分位（最近秩）应在 p50≈127.5 / p95≈242，实得 {p50:.1f}/{p95:.1f}")
    # 通道数不是 4 的形态（RGB8）也要能算——判据不能只在引擎当前格式上成立
    rgb = Png(256, 2, 3, bytes(v for x in range(256) for v in (x, x, x)) * 2, ())
    ok(clamp_stats(rgb)[0] == 1 / 256, f"RGB8 形态的钳位统计（实得 {clamp_stats(rgb)}）")

    # ⑦ 采集层的旗标守卫也在自检范围内：`--set` 若静默改坏配置，两侧量的都不是想要的档，
    # 而 ab/floor 全程绿（0 像素差照样判"逐位相同"）。smoke.selftest 的注释记着那次实测。
    # 包成 RegressError：量具自检的红要走本工具的报错口径，不要甩裸 traceback。
    try:
        checks.extend(smoke.selftest(quiet=True))
    except RuntimeError as err:
        raise RegressError(str(err)) from err

    # ⑧ **比对算子自己**要有锚点（2026-11-17 把红线从"逐位"换成"SSIM ≥ 档"之后，这条就是红线的
    #    承重墙）。方向性很要紧：SSIM 量具是往**绿**的方向坏的——恒等算出 0.99 也照样 PASS、
    #    NaN 会被读成"通过"、算子不在场只要"跳过"就全绿。逐位时代这三条都不需要，现在都需要。
    #    三条各钉一个失效形态，全合成图（不启引擎、不要设备，imgqa 只读盘）：
    #      · 恒等必须**逐位** 1.0（钉"地板自己漂移"：写成 ≥0.999999 就等于地板可调）
    #      · 12×12 反色的真改动必须掉到档**以下**（钉"档形同虚设"：档一旦被放宽到 0.9 这条红）
    #      · 2×2 图 ⟹ 窗永远不足半数 ⟹ `ssim` = null ⟹ 必须抛（钉"量不出被读成一个数"）
    #    变异红线：IMGQA 不在场改成"跳过" → ⑧ 第一条之前就红；`ssim_pair` 把 null 当 0 返回 →
    #    第三条红；档放宽到 >灵敏度 → 第二条红。
    with tempfile.TemporaryDirectory() as d:
        w8, h8 = 64, 64
        pat = bytes(v for y in range(h8) for x in range(w8)
                    for v in ((x // 8) * 31 % 256, (y // 8) * 17 % 256, 128, 255))
        pa = Path(d) / "a.png"
        pa.write_bytes(png_encode(w8, h8, 4, pat, 0))
        flipped = bytearray(pat)
        for y in range(20, 32):
            for x in range(16, 28):
                i = (y * w8 + x) * 4
                flipped[i:i + 3] = bytes(255 - c for c in flipped[i:i + 3])
        pb = Path(d) / "b.png"
        pb.write_bytes(png_encode(w8, h8, 4, bytes(flipped), 0))
        pt = Path(d) / "tiny.png"
        pt.write_bytes(png_encode(2, 2, 4, bytes([128]) * 16, 0))
        ident = ssim_pair(pa, pa, "st_id")
        ok(ident == 1.0, f"比对算子恒等必须**逐位** 1.0（实得 {ident!r}）")
        sblk = ssim_pair(pa, pb, "st_block")
        ok(sblk < SSIM_GATE_MIN,
           f"12×12 反色（真改动）必须掉到标定档 {SSIM_GATE_MIN} 以下（实得 {sblk:.6f}）")
        try:
            ssim_pair(pt, pt, "st_tiny")
        except RegressError:
            checks.append("2×2 图的「量不出」被拒绝（不读成 0 也不读成 1）")
        else:
            raise RegressError("自检失败：2×2 图（窗永远不足半数）竟然给了一个 SSIM 数")
        checks.append(f"比对算子锚点：恒等 {ident!r} / 真改动 {sblk:.6f} < 档 {SSIM_GATE_MIN}")

    # ⑨ 判定函数 `ssim_verdict` 的四个出口（纯函数，无引擎）。为什么单独立一组：换算是**算子**
    #    的事，判定是**分支**的事，而分支坏掉的方向同样是往绿——「SSIM < 地板」那条若写成
    #    「SSIM < 1」就会把本批引入的真改动放行；「⊆ 地板」若少了警告行就会被读成"验过了"。
    #    变异红线：`cross_s >= bar` 改成 `>= 0.9` → 第二条红；删掉地板分支的警告行 → 第三条红；
    #    把最后的 `return 1` 改 0 → 第四条红；`cross_pixels == 0` 的短路删掉 → 第一条红。
    bar = SSIM_GATE_MIN
    rc, ln = ssim_verdict(0, 0.5, bar)  # 逐位相同：SSIM 传荒谬值也不影响结论（平凡 1.0）
    ok(rc == 0 and "逐位相同" in ln[0], f"出口①：逐位相同短路（rc={rc} {ln[0][:24]}）")
    rc, ln = ssim_verdict(7, 0.99999999, bar)
    ok(rc == 0 and "SSIM ≥ 标定档" in ln[0] and len(ln) == 1,
       f"出口②：末位漂移放行、且地板完好时**不**多嘴（rc={rc} 行数 {len(ln)}）")
    rc, ln = ssim_verdict(7, 0.99999999, 0.9974)
    ok(rc == 0 and any("地板自己" in x for x in ln), "出口②附带：地板低于档时必须声明分辨率受限")
    rc, ln = ssim_verdict(7, 0.9990, 0.9974)
    ok(rc == 0 and "⊆ 既有 run-to-run 地板" in ln[0] and any("start-frame" in x for x in ln),
       f"出口③：差异 ⊆ 地板放行且给出恢复分辨率的下一步（rc={rc}）")
    rc, ln = ssim_verdict(7, 0.90, 0.99999999)
    ok(rc == 1 and "SSIM < 地板" in ln[0], f"出口④：跨构建比同构建还不像必须红（rc={rc}）")
    # 反向用例两条，方向相反，各钉一个"免死牌"形态：
    #   · 地板**完好**（≥档）时跨构建低于档 ⟹ 必须红。写成"低于档就找地板"会永远找不到地板
    #     （地板 ≥ 档 > 跨构建 ⟹ `cross >= floor` 不成立），但删掉这个前提的钝刀写法能。
    #   · 地板**烂到 0.50** 时 0.90 是放行——但必须**带着**"本臂分辨不出 + 下一步"两行出声；
    #     少了那两行，"差异 ⊆ 地板"就变成万能免死牌（这正是逐位时代它被判 FAIL 的原因）。
    rc, ln = ssim_verdict(7, 0.9990, 0.99999999)
    ok(rc == 1, "反向用例：地板完好（≥档）时，跨构建 0.9990 必须红，不许走「⊆ 地板」放行")
    rc, ln = ssim_verdict(7, 0.90, 0.50)
    ok(rc == 0 and any("采集口径要修" in x for x in ln) and any("--start-frame" in x for x in ln),
       "地板烂到 0.50 时的放行必须点名「本臂分辨不出」与下一步（否则「⊆ 地板」= 免死牌）")

    # ⑨ `--expect` 必须**影响退出码**（2026-11-18：`ab` 路径此前根本不调 `_check_expect`，
    #    `floor` 调了但忽略返回值 ⟹ 传错锚/传一个不存在的哈希，命令照样 rc=0。这是"看起来
    #    已完工"的典型形态：日志里没有那行，谁也不会怀疑锚没核）。三条出口各钉一次。
    s_hit = Shot("selftest", 0, Path("unused.png"), "abcdef0123456789", 0, 0, 0.0)
    ok(_check_expect([s_hit], "abcdef", quiet=True), "--expect 命中必须返回 True")
    ok(not _check_expect([s_hit], "000000", quiet=True), "--expect 不命中必须返回 False")
    ok(not _check_expect(
        [s_hit, Shot("selftest", 1, Path("unused.png"), "ffff", 0, 0, 0.0)],
        "abcdef", quiet=True), "--expect 在同构建多哈希时必须不作数（False）")

    if not quiet:
        print(f"[regress] 自检 {len(checks)} 项通过")
        for c in checks:
            print(f"          · {c}")


# ─────────────────────────────────────────────────────────────────────────────
# 4. 采集（复用 smoke 的 staging / 跑引擎 / error 计数）
# ─────────────────────────────────────────────────────────────────────────────


@dataclasses.dataclass
class Cfg:
    """一次比对两侧**必须完全相同**的东西（配置不同 = 比的不是同一件事）。"""

    aa: str | None = None
    size: tuple[int, int] | None = None
    frames: int = 8
    render_scale: float | None = None
    clip: int | None = None
    fsr_temporal: bool = False
    fsr_jitter: bool = False
    timeout: int = 120
    # 精确帧号采集（债-89 的 `/shotburst start_frame`，同 `just smoke --start-frame`）。
    # 🔴 为什么回归工具需要它：`frames` 的口径是「轮询到 frame ≥ N 的下一次收单」= 帧号随墙钟变，
    #    实测默认出厂档 5 次落帧 8/9/10 ⟹ 地板比的是**不同帧**（SSIM 0.9974），判据失去分辨率
    #    （模块 docstring 判据 6）。给了它 `frames` 不参与采集口径。
    start_frame: int | None = None
    # 与 just smoke --config-base 同源（qa 靶配置目录）。为什么回归工具需要它：VFX / 水面 /
    # SSR 这类特性的验收场景住在 `qa/configs/<name>/`，它们的配置基准不是出厂 `configs/`；
    # 没有这条就只能手改 build 副本再跑，而「忘复原」是静默的（smoke 模块 docstring 开篇）。
    # 两侧必须同源：配置不同 = 比的不是同一件事。
    config_base: Path | None = None
    # 与 just smoke --set 同源的通用配置注入（两侧必须同源：配置不同 = 比的不是同一件事）。
    # 为什么要有它：门控特性（EVSSM / IZB / meshlet-cull）的 A/B 只能在对开的档上做，
    # 而"门关逐位不变"单独构成假绿——B1b 迁移 barrier 时门开侧才是被测路径。
    overrides: tuple[str, ...] = ()

    def describe(self) -> str:
        return (f"aa={self.aa or '(随配置)'}"
                + f" size={f'{self.size[0]}x{self.size[1]}' if self.size else '(随配置)'}"
                + f" frames={self.frames}"
                + f" render_scale={self.render_scale if self.render_scale is not None else '(随配置)'}"
                + (f" clip={self.clip}" if self.clip is not None else "")
                + (f" start_frame={self.start_frame}" if self.start_frame is not None else
                   "（落帧随墙钟）")
                + (f" config_base={self.config_base}" if self.config_base is not None else "")
                + (f" set={list(self.overrides)}" if self.overrides else ""))


@dataclasses.dataclass
class Shot:
    tag: str
    index: int
    path: Path
    sha: str
    errors: int
    warnings: int
    secs: float
    _img: Png | None = None

    def img(self) -> Png:
        """懒解码（理由见模块 docstring 判据 4）。"""
        if self._img is None:
            self._img = png_decode_file(self.path)
        return self._img


def stage(cfg: Cfg, rpc_port: int | None = None) -> None:
    """把 cfg 铺成一次性配置（基准 = 仓库出厂 configs/，每次重建）。

    @param rpc_port 要 RPC 采集通路（`/shot` / `/shotburst`）时给端口：staging 里
           `diagnostics.rpc = true` + `rpc_port = N` 由 `smoke.stage_configs` 一次写好
           （键缺席就追加在表尾 = 后写赢，见 patch_or_append_lua）。不给 = 本调用不用 RPC。
    🔴 出图名**不在这里**：截图通路收敛后它是 `POST /shot` 的请求字段，写进 lua 就是
    一条"配置里写了、没人读"的空开关（退役前那枚自截 file 键就是这么删掉的）。
    """
    smoke.stage_configs(False, cfg.size, cfg.render_scale, cfg.aa,
                        cfg.clip, cfg.fsr_temporal, cfg.fsr_jitter,
                        config_base=cfg.config_base,
                        overrides=list(cfg.overrides), rpc_port=rpc_port)


def capture(tag: str, cfg: Cfg, runs: int, quiet: bool = False) -> list[Shot]:
    """同一构建连跑 runs 次，每次留一张 PNG + 文件哈希。

    为什么 runs > 1 而不是"跑一次比一次"：单次的哈希相同与否**不能**说明确定性
    （2026-10-09 那次 1 像素漂移要连拍 14 次才撞到 2 次）。地板必须同构建多次才量得出。

    为什么每次**一个进程**（而不是一个进程连拍 runs 张）：floor/ab 问的是「重放整条启动链
    会不会漂」，而单进程连拍问的是「同一进程内帧间是否确定」——两个不同的问题，后者归
    burst / cfgscan。把 capture 改成连拍 = 把地板悄悄换成一个更弱的判据，而读数长得一模一样。

    进程模型（P0 截图通路收敛，`git:docs/截图通路收敛_plan.md` §3）：`smoke.run_engine` =
    spawn → 等 RPC → 轮 `/state` 到 `frame >= cfg.frames` → `POST /shot` → `GET /state` →
    `POST /quit` → wait。端口整批共用一个（staging 只铺一次，runs 次跑的是**同一份配置**；
    上一进程已 `/quit` 收口，端口必然已释放——真没释放，引擎 warn 着关 RPC，失败响在
    「RPC 端口没起来」那条上，不会静默换臂）。error 行计数仍吃**完整日志**（迁移前后同口径）。
    """
    OUT.mkdir(parents=True, exist_ok=True)
    shot_file = f"{OUT.name}/{tag}.png"
    port = _free_port()
    stage(cfg, port)
    exe = smoke.check_prereq()
    shots: list[Shot] = []
    for i in range(runs):
        smoke.single_instance_or_die()
        code, log, secs, _state, _reply = smoke.run_engine(
            exe, cfg.timeout, syncval=False, port=port, frames=cfg.frames,
            shot_file=shot_file, start_frame=cfg.start_frame)
        (OUT / f"{tag}_{i}.log").write_text(log, encoding="utf-8")
        err_lines, warn_lines = smoke.count_severities(log)
        errors, warnings = len(err_lines), len(warn_lines)
        src = BUILD_KDX / shot_file
        if code != 0 or not src.is_file():
            raise RegressError(f"[{tag}] 第 {i} 次没出图（退出码 {code}, errors={errors}）"
                               f"\n日志尾部：\n{smoke.tail(log)}")
        dst = OUT / f"{tag}_{i}.png"
        shutil.copyfile(src, dst)
        src.unlink()
        shots.append(Shot(tag, i, dst, file_sha256(dst), errors, warnings, secs))
        if not quiet:
            print(f"[regress] {tag}#{i}  {shots[-1].sha[:12]}  {secs:.1f}s"
                  f"  errors={errors}")
    return shots


def device_of(shots: list[Shot]) -> str:
    """从引擎启动日志抓实际渲染 GPU（三机轮换，读数必须绑机器）。"""
    log = OUT / f"{shots[0].tag}_0.log"
    return smoke.gpu_of(log.read_text(encoding="utf-8", errors="replace")) if log.is_file() else "(未知)"


def summarize(tag: str, shots: list[Shot]) -> dict[str, int]:
    groups: dict[str, int] = {}
    for s in shots:
        groups[s.sha] = groups.get(s.sha, 0) + 1
    return groups


def floor_diff(shots: list[Shot]) -> tuple[Diff, int]:
    """同构建地板：各不同哈希的代表两两比对，取最大差异。返回 (地板, 不同哈希数)。"""
    reps = {}
    for s in shots:
        reps.setdefault(s.sha, s)
    kinds = len(reps)
    if kinds <= 1:
        return Diff(0, 0, None, ()), kinds
    items = list(reps.values())
    worst = Diff(0, 0, None, ())
    for i in range(len(items)):
        for j in range(i + 1, len(items)):
            d = diff_pixels(items[i].img(), items[j].img())
            if d.pixels > worst.pixels or (d.pixels == worst.pixels and d.max_lsb > worst.max_lsb):
                worst = d
    return worst, kinds


def cross_diff(a: list[Shot], b: list[Shot]) -> tuple[Diff, int]:
    """跨构建最大差异（只在不同文件哈希之间解码——相同即相同，见判据 4）。"""
    ra, rb = {}, {}
    for s in a:
        ra.setdefault(s.sha, s)
    for s in b:
        rb.setdefault(s.sha, s)
    pairs = [(x, y) for x in ra.values() for y in rb.values() if x.sha != y.sha]
    if not pairs:
        return Diff(0, 0, None, ()), 0
    worst = Diff(0, 0, None, ())
    for x, y in pairs:
        d = diff_pixels(x.img(), y.img())
        if d.pixels > worst.pixels or (d.pixels == worst.pixels and d.max_lsb > worst.max_lsb):
            worst = d
    return worst, len(pairs)


def within(a: Diff, b: Diff) -> bool:
    """a 是否不超过 b（像素数与 LSB 双双不超过；-1 = 形态不同，视为超过）。"""
    if a.pixels == 0:
        return True
    if a.pixels < 0 or b.pixels < 0:
        return False
    return a.pixels <= b.pixels and a.max_lsb <= b.max_lsb


# ─────────────────────────────────────────────────────────────────────────────
# 5. git / 构建（ab 的双构建编排）
# ─────────────────────────────────────────────────────────────────────────────


def git(*args: str) -> str:
    r = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        raise RegressError(f"git {' '.join(args)} 失败：{(r.stderr or r.stdout).strip()}")
    return r.stdout


def run_build(tag: str) -> float:
    t = time.monotonic()
    r = subprocess.run(["just", "build"], cwd=ROOT, capture_output=True, text=True)
    secs = time.monotonic() - t
    if r.returncode != 0:
        tail = "\n".join(((r.stdout or "") + (r.stderr or "")).splitlines()[-15:])
        raise RegressError(f"[{tag}] just build 失败：\n{tail}")
    return secs


def _disk_snapshot() -> str:
    """脏路径 → 磁盘内容 sha256 的排序快照（对 staged/unstaged 形态不敏感）。

    口径：`git status --porcelain -uall`（未跟踪目录展开到文件）逐行取路径——rename/copy
    行（`R `/`C `）取 `-> ` 右侧（磁盘上存在的是新路径）；磁盘不存在（删除）记哨兵。
    目录（= 子模块 gitlink）记 `<gitlink:HEAD:子仓脏状态摘要>`——父仓库 stash 只搬指针，
    子仓工作区不归它管；「目录当文件读」会直接 IsADirectoryError（2026-11-18 实测）。
    两遍 stash-pop 之间「形态可漂、内容不许丢」的核对只需要这一个视图。
    """
    entries = []
    for line in git("status", "--porcelain", "-uall").splitlines():
        xy, path = line[:2], line[3:]
        if "R" in xy or "C" in xy:
            path = path.split(" -> ", 1)[-1]
        p = ROOT / path
        if not p.exists():
            digest = "<deleted>"
        elif p.is_dir():
            # 子模块（gitlink）在 `status --porcelain` 里只给一个目录路径；对父仓库而言它的
            # "内容" = 记录的指针 + 子仓工作区是否脏。直接 read_bytes 会 IsADirectoryError
            # （2026-11-18 实测：升 lua_cpp 指针后 `just regress ab` 在这里崩在 stash 之前）。
            try:
                head = git("-C", path, "rev-parse", "HEAD").strip()
                inner = git("-C", path, "status", "--porcelain", "-uall")
                digest = "<gitlink:{}:{}>".format(
                    head, hashlib.sha256(inner.encode()).hexdigest()[:16])
            except RegressError:
                digest = "<dir>"
        else:
            digest = hashlib.sha256(p.read_bytes()).hexdigest()
        entries.append(f"{path}\t{digest}")
    return "\n".join(sorted(entries))


@contextlib.contextmanager
def baseline_checkout(ref: str):
    """把工作树切到 ref（构建基线二进制用），**无论成败都恢复现场**。

    两条路径：
      · ref == HEAD 且工作树脏 → `git stash push -u`（不 checkout，避免动 HEAD）
      · ref != HEAD            → `git checkout --detach <ref>`（脏的话先 stash）
    恢复后**核对磁盘内容**与进场逐字节相同——不一致就点名，绝不留下
    "以为恢复了"的状态（丢用户改动是这个工具唯一不可接受的失败）。

    ⚠ 核对的是**内容**，不是 `git status` 形态（2026-10-11 修）：`stash pop` 不保留
    staged/unstaged 区分（`M ` 回场变 ` M`、暂存新文件 `A ` 回场变 `??`），按 status
    或 `git diff HEAD` 全文比对会把「内容完好、形态漂移」误报成「恢复失败」并吞掉
    后面的判定段（15.3B/C 连撞两次；后者对「暂存新文件回场变未跟踪」同样误报——
    `diff HEAD` 看不见未跟踪文件）。快照 = 每个脏路径的磁盘内容 sha256（删除记哨兵），
    形态怎么漂、内容不丢就同值。
    """
    orig = git("rev-parse", "HEAD").strip()
    before_snap = _disk_snapshot()
    dirty = bool(git("status", "--porcelain").strip())
    msg = f"regress-baseline-{time.strftime('%Y%m%dT%H%M%S')}"
    stashed = detached = False
    stash_sha = ""
    try:
        if dirty:
            git("stash", "push", "-u", "-m", msg)
            stashed = True
            # 立刻记下**这次 stash 的 commit SHA**（不是索引）：并发 stash 不会骗它。
            stash_sha = git("rev-parse", "stash@{0}").strip()
            if git("status", "--porcelain").strip():
                raise RegressError("stash 之后工作树仍不干净（多半是 skip-worktree/assume-unchanged）"
                                   "——已中止，构建没动")
        if ref != orig:
            git("checkout", "--quiet", "--detach", ref)
            detached = True
        yield
    finally:
        problems: list[str] = []
        if detached:
            if subprocess.run(["git", "checkout", "--quiet", "--detach", orig],
                              cwd=ROOT, capture_output=True, text=True).returncode != 0:
                problems.append(f"git checkout --detach {orig[:8]} 失败")
        if stashed:
            idx = _find_stash(stash_sha, msg)
            if idx is None:
                problems.append(f"找不到本次建的 stash（sha={stash_sha[:12]} msg={msg}）"
                                "——手工核对 `git stash list` 后 pop 它")
            elif subprocess.run(["git", "stash", "pop", f"stash@{{{idx}}}"],
                                cwd=ROOT, capture_output=True, text=True).returncode != 0:
                problems.append(f"git stash pop stash@{{{idx}}} 冲突 → 手工执行它")
        if _disk_snapshot() != before_snap:
            problems.append("恢复后磁盘内容与进场不一致（脏路径逐个 sha256 核对）")
        if problems:
            raise RegressError("现场恢复失败，**先别继续改代码**：\n  - "
                               + "\n  - ".join(problems)
                               + f"\n进场 HEAD={orig[:12]} stash={stashed} sha={stash_sha[:12]}")


def _find_stash(sha: str, msg: str) -> int | None:
    """按 **commit SHA** 找本次 stash 的索引（message 只作兜底）。

    踩过的坑（2026-10-09 第一次跑 `ab` 就撞上）：`%s` 对 stash 是**reflog 主题**
    `On master: <msg>`，不是 `<msg>` ⟹ 按 message 全等匹配永远找不到 ⟹ pop 不执行
    ⟹ 用户改动静静留在 stash 里，而工具只留下一句"找不到 stash"。所以主判据用 SHA：
    它同时免疫 message 变形与"期间用户又 stash 了一次"导致的索引漂移。
    `%x09` 是 git 自己的制表符转义——写 `\\t` 会被 pretty-format 吞成字母 t。
    """
    for line in git("stash", "list", "--format=%gd%x09%H%x09%s").splitlines():
        cols = line.split("\t")
        if len(cols) != 3:
            continue
        ref, entry_sha, subject = cols
        if entry_sha != sha and not subject.strip().endswith(msg):
            continue
        m = re.match(r"stash@\{(\d+)\}", ref)
        if m:
            return int(m.group(1))
    return None


# ─────────────────────────────────────────────────────────────────────────────
# 6. 子命令
# ─────────────────────────────────────────────────────────────────────────────


def banner(cfg: Cfg) -> None:
    print(f"[regress] 主机 {socket.gethostname()} · {platform.system()} {platform.release()}"
          f" · {smoke.git_state()}")
    print(f"[regress] 配置 {cfg.describe()}")
    for note in smoke.stale_shaders():
        print(f"[regress] 注意（陈旧 SPV）: {note}")
    if newer := smoke.stale_binary():
        print(f"[regress] 注意（二进制早于源）: {', '.join(newer)}")


def cmd_floor(args: argparse.Namespace) -> int:
    cfg = cfg_from(args)
    banner(cfg)
    shots = capture("floor", cfg, args.runs)
    # 钳位自检在**地板统计之前**（每轮一张，含逐位相同的那些轮）：地板 = 0 差异在钳位帧上
    # 只说明"这张图对噪声也没有分辨力"，不是"本机逐位稳定"（债-141 的假绿形态）。
    clamped: list[str] = []
    clamp_gate(shots, clamped)
    floor, kinds = floor_diff(shots)
    ssim_floor, spairs = ssim_worst(shots, None, "floor")
    print(f"\n[regress] 同构建地板（{args.runs} 次）：{kinds} 种文件哈希 "
          f"{ {k[:8]: v for k, v in summarize('floor', shots).items()} }")
    print(f"[regress]   最大差异 = {floor}")
    print(f"[regress]   SSIM 地板 = {ssim_floor:.10f}（{spairs} 对不同哈希，取最不像的一对；"
          f"标定档 {SSIM_GATE_MIN}）"
          + ("  ⟹ 0 对 = 各次同一哈希，地板没采到样本，这个 1.0 是平凡值" if spairs == 0 else ""))
    errs = sum(s.errors for s in shots)
    if errs:
        print(f"[regress]   error 行合计 {errs}（逐次见 {rel(OUT)}/floor_*.log）")
    if args.expect and not _check_expect(shots, args.expect):
        print("[regress] 🔴 --expect 不命中 ⟹ 本跑不能当红线证据（退出码 1）")
        return clamp_finish(clamped, 1)
    if kinds > 1:
        # 2026-11-17 的口径：逐位漂移本身**不再是缺陷**，只要图仍是同一张（SSIM ≥ 档）。地板
        # 低于档才是问题——那意味着本臂连"像不像"都量不出来（实测主因 = 落帧不确定，判据 6）。
        if ssim_floor >= SSIM_GATE_MIN:
            print(f"[regress] 结论：存在 run-to-run **逐位**漂移，但折算到图仍是同一张图"
                  f"（SSIM {ssim_floor:.10f} ≥ 档 {SSIM_GATE_MIN}）⟹ 不是缺陷；"
                  "任何位比读数都要先与这个地板对照再归因（ab 自动做）")
            return clamp_finish(clamped, 0 if not errs else 1)
        print(f"[regress] 🔴 结论：**同构建 SSIM 地板（{ssim_floor:.10f}）低于标定档**"
              f"（{SSIM_GATE_MIN}）⟹ 本臂量不出这个量级的改动")
        print("[regress]   先判是不是**落帧不确定**（本工具 docstring 判据 6）：看上面每次的"
              "落帧是否同一帧；不是 → 加 `--start-frame N` 重跑（精确帧号，债-89）")
        print("[regress]   确实是同帧还差这么多 → 这才是本机 nondeterminism，登记成债再回来收")
        return clamp_finish(clamped, 1)
    print("[regress] 结论：本机构建在此配置下逐位稳定")
    return clamp_finish(clamped, 0 if not errs else 1)


def _check_expect(shots: list[Shot], expect: str, quiet: bool = False) -> bool:
    """`--expect` 的唯一判点：返回是否命中；**同构建多哈希 = 不作数 = False**。

    🔴 2026-11-18 修复：本函数原来只打印、不返回，且 `cmd_ab` 根本没调它（`floor` 调了也忽略
    返回值）⟹ 传错红线、甚至传一个不存在的哈希，整条命令照样 rc=0。两个调用点现在都把 False
    折进退出码，selftest ⑨ 钉住三条出口（命中 / 不命中 / 多哈希不作数）。
    """
    shas = {s.sha for s in shots}
    if len(shas) > 1:
        if not quiet:
            print(f"[regress] --expect 不作数：多次运行本身就有 {len(shas)} 种哈希")
        return False
    sha = shas.pop()
    hit = sha.startswith(expect.lower())
    if not quiet:
        print(f"[regress] --expect {expect}… → 文件哈希 {sha[:16]}… {'命中' if hit else '不命中'}")
        if not hit:
            print("[regress]   先确认这条红线是哪台机器/哪个配置（红线绑机），再怀疑代码")
    return hit


def ssim_verdict(cross_pixels: int, cross_s: float, floor_s: float,
                 bar: float = SSIM_GATE_MIN) -> tuple[int, list[str]]:
    """`ab` 的**判定本体**（纯函数：不跑引擎、不解码 ⟹ selftest 能把四个出口逐个钉死，
    包括"什么该红"与"什么不该红"两个方向）。返回 (退出码, 打印行)。

    四态口径见模块 docstring 的「归因四态」表。两条不显然的：
      · `cross_pixels == 0`（逐位相同）时 `cross_s` 传什么**都不影响**结论——SSIM 是文件相同的
        平凡 1.0，没必要为它解码（所以调用方可以在那之前短路）。
      · 「差异 ⊆ 地板」只在**地板自己低于档**时可达（见那个分支的注释）；它放行但必须带
        "本臂分辨不出"的警告行——没有那行就会被人读成"验过了"。
    """
    if cross_pixels == 0:
        return 0, ["[regress] 判定：**逐位相同** ✅（SSIM 恒为 1.0，不必测；"
                   "同构建若有漂移见上面地板）"]
    if cross_s >= bar:
        out = [f"[regress] 判定：**SSIM ≥ 标定档** ✅ 仍是同一张图（{cross_s:.10f} ≥ {bar}）"]
        if floor_s < bar:
            out.append(f"[regress]   ⚠ 但本臂**地板自己**也只有 {floor_s:.10f} < 档 ⟹ 这一臂的"
                       "分辨率只有「1−地板」那么大，别把这条绿读成「改动小」"
                       "（判据 6：`--start-frame`）")
        return 0, out
    if cross_s >= floor_s:
        # 可达性守卫（不是装饰）：cross < bar 且 cross ≥ floor 只在 floor < bar 时可能成立。
        # 若哪天有人把这里改成"地板也算 PASS"而忘了这个前提，下面这条断言会红（selftest ⑨）。
        assert floor_s < bar, "此分支只在地板低于档时可达"
        return 0, [
            f"[regress] 判定：**差异 ⊆ 既有 run-to-run 地板** ⟹ 不是本批引入"
            f"（跨构建 {cross_s:.10f} ≥ 地板 {floor_s:.10f}，档 {bar}）",
            "[regress]   ⚠ 这条放行是**有条件**的：本臂地板已低于标定档，所以它本来就分辨不出"
            "这个量级的改动。把它当成一次「采集口径要修」的出声，不是「验过了」：",
            "[regress]   下一步 = 带 `--start-frame N` 重跑（精确帧号，债-89）；同帧仍这样才是"
            "本机 nondeterminism，登记成债"]
    return 1, [f"[regress] 判定：**SSIM < 地板** ❌ 跨构建比同构建还不像 ⟹ 本批引入"
               f"（跨构建 {cross_s:.10f} < 地板 {floor_s:.10f}，档 {bar}）"]


def cmd_ab(args: argparse.Namespace) -> int:
    cfg = cfg_from(args)
    banner(cfg)
    head = git("rev-parse", "HEAD").strip()
    ref = args.ref
    if ref == "HEAD":
        ref = head
    if not git("status", "--porcelain").strip() and ref == head:
        raise RegressError("工作树相对 HEAD 干净且 --ref 就是 HEAD ⟹ 两侧是同一份代码，"
                           "没有可比的东西。要量本机噪声地板用 `floor`；要比历史提交用 "
                           "`--ref <sha>`")

    print(f"[regress] A = 工作树现状 · B = {ref[:12]}")
    print(f"[regress] A 侧构建…")
    print(f"[regress]   just build {run_build('A'):.1f}s")
    a = capture("A_worktree", cfg, args.runs)
    # 🔴 钳位自检在 **sha 比对之前**、两侧各逐张（债-141 工作包 2）。为什么不等比完再问：
    # 钳位帧上两侧大概率**就是**逐位相同（差异全被截断吃掉），"先比后问"会让 0 差异先出声、
    # 把钳位降级成一句附注——本批 24 张白屏图的"on/off 逐位相同"正是这样被读成等价的。
    clamped: list[str] = []
    clamp_gate(a, clamped)

    with baseline_checkout(ref):
        print(f"[regress] B 侧构建（{ref[:12]}）…")
        print(f"[regress]   just build {run_build('B'):.1f}s")
        b = capture("B_baseline", cfg, args.runs)
    clamp_gate(b, clamped)

    # 恢复后再构建一次：别把用户的 build 目录留在基线二进制上
    print(f"[regress] 恢复现场后重建工作树二进制…")
    print(f"[regress]   just build {run_build('A-restored'):.1f}s")

    ka = summarize("A", a)
    kb = summarize("B", b)
    floor_a, na = floor_diff(a)
    floor_b, nb = floor_diff(b)
    cross, pairs = cross_diff(a, b)
    print("\n[regress] ── 结果 ──")
    print(f"[regress] 设备        : {device_of(a)}")
    print(f"[regress] A 文件哈希  : { {k[:8]: v for k, v in ka.items()} }")
    print(f"[regress] B 文件哈希  : { {k[:8]: v for k, v in kb.items()} }")
    print(f"[regress] A 同构建地板: {na} 种哈希，最大 {floor_a}")
    print(f"[regress] B 同构建地板: {nb} 种哈希，最大 {floor_b}")
    print(f"[regress] A×B 跨构建  : {pairs} 对不同哈希，最大 {cross}")

    # `--expect` 对 **A 侧**核对（argparse 的 help 原文）。2026-11-18 之前这条分支根本没调
    # `_check_expect` ⟹ 传了锚也静默不作数；现在 False 直接折进退出码。
    if args.expect and not _check_expect(a, args.expect):
        print("[regress] 🔴 --expect 不命中 ⟹ 本跑不能当红线证据（退出码 1）")
        return clamp_finish(clamped, 1)

    # 像素哈希（只在文件哈希已经不同时才有信息量，但这里给出来是为了能一眼看出
    # "PNG 编码变了而画面没变"这种罕见但会误导人的情形）
    if set(ka) | set(kb) != set() and len(set(ka) | set(kb)) > 1:
        pa = {pixel_sha256(s.img()) for s in a}
        pb = {pixel_sha256(s.img()) for s in b}
        print(f"[regress] A 像素哈希  : { {k[:8]: 1 for k in pa} }")
        print(f"[regress] B 像素哈希  : { {k[:8]: 1 for k in pb} }")
        if pa == pb:
            print("[regress]   文件哈希不同但**像素逐位相同** ⟹ PNG 编码本身变了"
                  "（libpng 版本 / chunk 集合），画面没变 ⟹ 判定 PASS"
                  "（编码变了要单独查，但它不是「画面变了」）")
            return clamp_finish(clamped, 0)

    # ── 判定：SSIM ≥ 标定档（2026-11-17 裁决）。逐位面只在这里当**旁证**打印 ──
    fa, npa = ssim_worst(a, None, "ab_floorA")
    fb, npb = ssim_worst(b, None, "ab_floorB")
    floor_s = min(fa, fb)
    cross_s, npc = ssim_worst(a, b, "ab_cross")
    print(f"[regress] A 侧 SSIM 地板: {fa:.10f}（{npa} 对） ｜ B 侧: {fb:.10f}（{npb} 对）")
    print(f"[regress] A×B 跨构建 SSIM: {cross_s:.10f}（{npc} 对，取最不像的一对）"
          f" ｜ 标定档 {SSIM_GATE_MIN}")
    floor = max(floor_a, floor_b, key=lambda d: (d.pixels, d.max_lsb))
    rc, lines = ssim_verdict(cross.pixels, cross_s, floor_s)
    for line in lines:
        print(line)
    print(f"[regress]   逐位面（旁证，不参与判定）：跨构建 {cross}；地板 {floor}")
    return clamp_finish(clamped, rc)


def _parse_attachments(csv: str) -> list[str]:
    """`--attachments a,b` → 去空白、去空串、去重（顺序保留 = 点名顺序）。"""
    names: list[str] = []
    for part in csv.split(","):
        name = part.strip()
        if name and name not in names:
            names.append(name)
    if not names:
        raise RegressError("--attachments 至少要列一枚附件（缺省会让 rawdiff 拿全部附件去判，"
                           "其中不在图里的会 404 —— 这不是「没指定」而是「判错了对象」）")
    return names


def capture_raw_arm(arm: str, cfg: Cfg, runs: int, start_frame: int,
                    attachments: list[str], port: int) -> list[Path]:
    """一臂 = `runs` 次独立引擎进程，每次 `/readback` 钉绝对帧号，落 `raw/<arm>/r<i>/`。

    为什么每次一个进程：`rawdiff` 的 a1/a2 是**同构建两跑**，问的是"整条启动链重放会不会抖"；
    同进程连拍量的是另一个问题（那归 burst）。四份落帧必须都是 `start_frame`：引擎侧用
    `resolveFrameAnchor` 保证，这里再用回包 `frame` 与 `manifest.frame` 双重自证（客户端侧，
    不靠服务端自觉）。

    🔴 每跑起跑前删目录：上一次的 `manifest.json` / `raw_*.bin` 留着会被当成这一跑的证据，
    而这一跑可能根本没写盘（假绿）。日志写在 run 目录**外面**，免得混进 rawdiff 的输入面。
    """
    exe = smoke.check_prereq()
    dirs: list[Path] = []
    for i in range(runs):
        smoke.single_instance_or_die()
        run_dir = RAW_OUT / arm / f"r{i}"
        if run_dir.exists():
            shutil.rmtree(run_dir)
        run_dir.mkdir(parents=True)
        log_path = RAW_OUT / arm / f"r{i}.log"
        body = {"dir": str(run_dir), "attachments": attachments,
                "start_frame": start_frame}
        with log_path.open("wb") as logf:
            proc = subprocess.Popen([f"./{smoke.EXE_NAME}"], cwd=BUILD_KDX,
                                    env=dict(os.environ, KDX_CONFIG_DIR=str(smoke.STAGING)),
                                    stdout=logf, stderr=subprocess.STDOUT)
            reply: dict = {}
            quit_err: str | None = None
            try:
                _wait_rpc(port, proc, cfg.timeout, log_hint=rel(log_path))
                reply = _rpc(port, "/readback", body, timeout=max(60, cfg.timeout))
                if reply.get("ok") is not True:
                    raise RegressError(f"[{arm}#{i}] /readback 回包 ok≠true：{reply}")
                echo = reply.get("frame")
                if echo != start_frame:
                    raise RegressError(f"[{arm}#{i}] /readback 回包 frame={echo!r} ≠ 锚点 "
                                       f"{start_frame} —— 这张图不知道是第几帧，不能当同落帧证据")
            finally:
                quit_err = smoke.quit_and_wait(proc, port)
        log = log_path.read_text(encoding="utf-8", errors="replace")
        err_lines, warn_lines = smoke.count_severities(log)
        code = proc.returncode if proc.returncode is not None else -1
        if quit_err or code != 0 or err_lines:
            raise RegressError(f"[{arm}#{i}] 引擎退出码 {code} / error 行 {len(err_lines)}"
                               + (f" / 收尸：{quit_err}" if quit_err else "")
                               + f"\n日志尾部：\n{smoke.tail(log)}")
        manifest = run_dir / "manifest.json"
        if not manifest.is_file():
            raise RegressError(f"[{arm}#{i}] /readback 说写了 {run_dir}，但没有 manifest.json"
                               f"（rawdiff 的前置）——日志 {rel(log_path)}")
        try:
            got_frame = json.loads(manifest.read_text(encoding="utf-8"))["frame"]
        except (OSError, ValueError, KeyError) as exc:
            raise RegressError(f"[{arm}#{i}] 读不到 {rel(manifest)} 的 frame：{exc}") from None
        if got_frame != start_frame:
            raise RegressError(f"[{arm}#{i}] manifest.frame={got_frame!r} ≠ 锚点 {start_frame}"
                               " —— 四份落帧不齐时 rawdiff 的逐位相同是假证据，硬失败")
        print(f"[regress] raw {arm}#{i}  frame={got_frame}  files={len(reply.get('files', []))}"
              f"  errors=0  → {rel(run_dir)}")
        dirs.append(run_dir)
    return dirs


def cmd_raw(args: argparse.Namespace) -> int:
    """`just regress raw`：A=工作树 / B=ref，各两跑同锚采集 → 调 `imgqa rawdiff` 并透传判定。"""
    if not IMGQA.exists():
        raise RegressError(f"raw 判据不在场：{rel(IMGQA)} 不存在 ⟹ 先 `just tools-check`；"
                           "没有 rawdiff 时判据不许自称通过（同 IMGQA 的既有纪律，不许回落到 PNG）")
    if args.runs != 2:
        raise RegressError(f"`raw` 判据固定每臂两跑（a1/a2、b1/b2），收到 --runs {args.runs}；"
                           "多跑的份数 rawdiff 没有入口，静默忽略 = 假证据")
    attachments = _parse_attachments(args.attachments)
    cfg = cfg_from(args)
    banner(cfg)
    head = git("rev-parse", "HEAD").strip()
    ref = head if args.ref == "HEAD" else args.ref
    print(f"[regress] raw 面：A = 工作树现状 · B = {ref[:12]} · "
          f"锚 frame={args.start_frame} · 附件 {len(attachments)} 枚")
    print("[regress]   分类与判定全部由 `imgqa rawdiff` 给，本工具只核对采集前置并透传")

    port = _free_port()
    print("[regress] A 侧构建…")
    print(f"[regress]   just build {run_build('A'):.1f}s")
    stage(cfg, port)
    a = capture_raw_arm("A", cfg, args.runs, args.start_frame, attachments, port)

    with baseline_checkout(ref):
        print(f"[regress] B 侧构建（{ref[:12]}）…")
        print(f"[regress]   just build {run_build('B'):.1f}s")
        stage(cfg, port)
        b = capture_raw_arm("B", cfg, args.runs, args.start_frame, attachments, port)

    print("[regress] 恢复现场后重建工作树二进制…")
    print(f"[regress]   just build {run_build('A-restored'):.1f}s")

    RAW_OUT.mkdir(parents=True, exist_ok=True)
    js = RAW_OUT / "rawdiff.json"
    cmd = [str(IMGQA), "rawdiff", "--a1", str(a[0]), "--a2", str(a[1]),
           "--b1", str(b[0]), "--b2", str(b[1]),
           "--attachments", ",".join(attachments), "--json", str(js)]
    print(f"\n[regress] → {' '.join(cmd[1:-2])} …\n")
    r = subprocess.run(cmd, capture_output=True, text=True)
    print(r.stdout, end="")
    if r.stderr:
        print(r.stderr, end="", file=sys.stderr)
    if r.returncode not in (0, 1):
        raise RegressError(f"imgqa rawdiff 前置/工具失败（rc={r.returncode}）："
                           "四份不可比 / 附件不齐 / 容器坏；上面是它的原文，不把 rc=3 "
                           "读成「判定通过」")
    print(f"[regress] 判定：rawdiff rc={r.returncode} → "
          f"{'PASS ✅' if r.returncode == 0 else 'FAIL ❌'}（逐附件分类/地板/跨臂读数见上表，"
          f"机器可读表 {rel(js)}）")
    return r.returncode


def cmd_burst(args: argparse.Namespace) -> int:
    cfg = cfg_from(args)
    banner(cfg)
    warmup = args.warmup if args.warmup is not None else _default_warmup(args.aa)
    OUT.mkdir(parents=True, exist_ok=True)
    port = _free_port()
    # RPC 门与端口由 staging 一次写好。这里**没有**任何"截图开关"要关：配置驱动的一次性自截
    # 模式已整条删除（它当年与 /shotburst 抢同一个回读槽，所以要强制关；现在抢槽的一方不存在了）。
    stage(cfg, port)
    print(f"[regress] RPC 127.0.0.1:{port}（连拍走 /shotburst）")

    log_path = OUT / "burst.log"
    with open(log_path, "wb") as logf:
        proc = subprocess.Popen([f"./{smoke.EXE_NAME}"], cwd=BUILD_KDX,
                                env=dict(os.environ, KDX_CONFIG_DIR=str(smoke.STAGING)),
                                stdout=logf, stderr=subprocess.STDOUT)
        try:
            _wait_rpc(port, proc, args.timeout)
            frame = _wait_frame(port, warmup, proc, args.timeout)
            print(f"[regress] 预热到 frame={frame}，连拍 {args.n} 帧…")
            files = _rpc(port, "/shotburst", {"n": args.n, "dir": str(OUT),
                                              "prefix": "burst_"},
                         timeout=max(60, args.n * 5))["files"]
            if len(files) != args.n:
                raise RegressError(f"/shotburst 只交了 {len(files)}/{args.n} 张")
        finally:
            with contextlib.suppress(Exception):
                _rpc(port, "/quit", {}, timeout=10)
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                proc.kill()
                raise RegressError("POST /quit 后引擎没退出——日志 "
                                   f"{rel(log_path)}（并行红线：先 pgrep -x kdx 清残留）")

    shots = [Shot("burst", i, BUILD_KDX / f, file_sha256(BUILD_KDX / f), 0, 0, 0.0)
             for i, f in enumerate(files)]
    errs, _ = smoke.count_severities(log_path.read_text(encoding="utf-8", errors="replace"))
    groups: dict[str, int] = {}
    for s in shots:
        groups[s.sha] = groups.get(s.sha, 0) + 1
    print(f"[regress] {args.n} 帧 → {len(groups)} 种文件哈希"
          + (f"，error 行 {len(errs)}" if errs else ""))
    # 钳位自检逐帧（同哈希走缓存，见 _CLAMP_MEMO）。为什么连拍也要问：周期是**统计判据的
    # 输入**，而钳位帧上"相邻帧差为 0"既可能是"无时域状态"也可能是"差异全被截断"——
    # 这两种解释在钳位帧上无法区分，只能先排除后者（债-141 §8.1 那条纪律的连拍版）。
    clamped: list[str] = []
    clamp_gate(shots, clamped)

    period = _min_period([s.sha for s in shots])
    if period is None:
        print(f"[regress] 未在同相位意义下收敛：{args.n} 帧内不存在 lag ≤ {args.n // 2} 的逐位重复")
    else:
        print(f"[regress] **实测最小同相位周期 = {period} 帧**（lag-{period} 全部逐位相同）")
        if args.expect_period and period != args.expect_period:
            print(f"[regress] 与期望周期 {args.expect_period} 不符 ❌")
            return clamp_finish(clamped, 1)
    if args.lag:
        bad = [(i, i + args.lag) for i in range(args.n - args.lag)
               if shots[i].sha != shots[i + args.lag].sha]
        if not bad:
            print(f"[regress] lag-{args.lag} 同相位逐位相同 ✅（{args.n - args.lag} 对）")
            _lag_control(shots, args.lag)
            return clamp_finish(clamped, 0)
        # 逐对报形态，不只报第一对：本机 TAA 交付档的 lag-16 残余差异只落在**固定几个
        # 像素**上（2026-10-09 实测 4 个锚点、恰 1 LSB），"哪几对不等、差在哪"就是归因
        # 信息（只报第一对会把它降级成一句"有 9 对不等"）。
        print(f"[regress] lag-{args.lag} **不**逐位相同 ❌：{len(bad)}/{args.n - args.lag} 对不等")
        for i, j in bad[:12]:
            d = diff_pixels(shots[i].img(), shots[j].img())
            print(f"[regress]   frame {i:>3} vs {j:>3} → {d}")
        if len(bad) > 12:
            print(f"[regress]   …其余 {len(bad) - 12} 对略")
        _lag_control(shots, args.lag)
        return clamp_finish(clamped, 1)
    return clamp_finish(clamped, 0)


def _lag_control(shots: list[Shot], lag: int) -> None:
    """用**同一次采集内部**的相邻帧差当异相位对照，把"周期成立"与"残余漂移"分开。

    为什么要有这一行：lag-N 位比红了有两种完全不同的原因——① 周期根本不是 N（相位错位，
    差异是**全屏几万像素**）；② 周期对，但本机存在 1 LSB 级漂移（差异是**几个像素**）。
    只看 lag-N 的读数分不出这两者，而它们的处置完全相反（① 查渲染，② 归因后放行判断）。
    对照不需要任何外部基线或豁免清单：相邻帧（lag-1）在抖动型时域滤波下**必然**是异相位，
    它的差异就是"相位不同该差多少"的当场刻度。
    """
    if lag <= 1 or len(shots) < 2:
        return
    d1 = diff_pixels(shots[0].img(), shots[1].img())
    if d1.pixels == 0:
        print("[regress] 对照：lag-1 差异为 0 ⟹ 本档无时域状态，lag 判据退化为"
              "「帧间逐位相同」（周期 1）")
        return
    dn = diff_pixels(shots[0].img(), shots[lag].img()) if lag < len(shots) else None
    if dn is None:
        return
    print(f"[regress] 对照：lag-1（异相位）= {d1.pixels} 像素 / ≤{d1.max_lsb} LSB，"
          f"lag-{lag} = {dn.pixels} 像素 / ≤{dn.max_lsb} LSB")
    if dn.pixels * 100 <= d1.pixels:
        print(f"[regress]   ⟹ lag-{lag} 差异比异相位对照小 {d1.pixels // max(1, dn.pixels)} 倍"
              " ⟹ **周期成立，残余是 1 LSB 级漂移，不是相位错位**")
    else:
        print(f"[regress]   ⟹ lag-{lag} 差异与异相位对照同量级 ⟹ **周期不是 {lag}**，"
              "先查相位/周期本身，别去解释残余")


def _default_warmup(aa: str | None) -> int:
    """按抗锯齿态选预热帧数，**不许一个默认值通吃**。

    实测（本机 8060S，aa=taa 交付配置，lag-16 位比）：warmup=200 → 首对差 80838 像素
    / ≤6 LSB 且遍布全屏；warmup=1200 → 16 对里 14 对逐位相同、余下 2 对只差 1 像素
    / 1 LSB。根因 = 历史是 α_long=0.01 的指数累积（时间常数 ~100 帧），**位级**收敛
    要上千帧，而"lag-16 同相位逐位相同"这条出口只在收敛之后才成立。
    ⟹ 默认值取 48 会让 taa 档稳定读出一个假的"周期不成立"（2026-10-09 本工具第一次
       跑 taa 档就是这么撞上的）。
    """
    return 16 if aa in (None, "off") else 1200


def _min_period(shas: list[str]) -> int | None:
    """最小 L ≥ 1 使所有 i 有 shas[i] == shas[i+L]（i+L < n）。

    为什么量而不写死：TAA 的 16 是 Halton 周期，FSR 的相位数是 vendor 内部按
    上屏/渲染比算的（0.75 档实测 14）。把常数抄进工具 = 换档后工具"仍然通过"而判据
    早已不是那条判据。
    """
    n = len(shas)
    for lag in range(1, n // 2 + 1):
        if all(shas[i] == shas[i + lag] for i in range(n - lag)):
            return lag
    return None


def _free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def _wait_rpc(port: int, proc: subprocess.Popen, timeout: int,
              log_hint: str = "") -> None:
    """等 RPC 端口能连上。`log_hint` = 报错里指的日志路径（默认 burst 自己那份）。

    200ms 档只用在**启动等待**（引擎起来要 ~10s，轮得再细也不省时间）；
    等帧的轮询档见 `_wait_frame` 的 `poll`。
    """
    where = log_hint or rel(OUT / "burst.log")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RegressError(f"引擎在 RPC 起来之前就退了（退出码 {proc.returncode}）"
                               f"——日志 {where}")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                return
        except OSError:
            time.sleep(0.2)
    raise RegressError(f"{timeout}s 内 RPC 端口 {port} 没起来（diagnostics.rpc 没生效？"
                       f"no_vvl/门被别处盖掉？）——日志 {where}")


def _wait_frame(port: int, want: int, proc: subprocess.Popen, timeout: int,
                poll: float = 0.1, tolerant: bool = False) -> int:
    """等引擎跑到 `frame >= want`，返回实际帧号。

    @param poll 轮询间隔（秒）。smoke 的出图帧判据传 0.002：轮得越粗，**实际收单帧号离 want
           越远**（靶配置帧循环极快），帧号口径就靠运气；localhost 往返是亚毫秒级，2ms 档
           的开销可忽略。burst 的预热（等到 1200 帧那种）用默认 0.1s 就够。
    @param tolerant True = `/state` 暂时失败也继续轮：它在**帧边界**兑现，没到边界就 504，
           那是「还没到时候」而不是故障。False（burst 旧口径）= 连不上就当场报，早死早好。
    """
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            st = _rpc(port, "/state", timeout=5)
        except RegressError:
            if not tolerant:
                raise
            st = {}
        frame = int(st.get("frame", 0))
        if frame >= want:
            return frame
        if proc.poll() is not None:
            raise RegressError("引擎在预热期间退出")
        time.sleep(poll)
    raise RegressError(f"{timeout}s 内没跑到 frame={want}")


def _rpc(port: int, path: str, body: dict | None = None, timeout: float = 10) -> dict:
    url = f"http://127.0.0.1:{port}{path}"
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data,
                                 method="POST" if body is not None else "GET",
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return json.loads(resp.read())
    except urllib.error.HTTPError as exc:
        raise RegressError(f"{path} → HTTP {exc.code}: {exc.read().decode('utf-8', 'replace')[:200]}")
    except (urllib.error.URLError, TimeoutError) as exc:
        raise RegressError(f"{path} 无响应：{exc}")


# ─────────────────────────────────────────────────────────────────────────────
# 7. CLI
# ─────────────────────────────────────────────────────────────────────────────


def cfg_from(args: argparse.Namespace) -> Cfg:
    # size 解析复用 smoke.parse_size：同一旗标有两种宽容度 = 一条路放行另一条路报错
    return Cfg(aa=args.aa, size=smoke.parse_size(args.size),
               frames=args.frames, render_scale=args.render_scale,
               clip=args.clip,
               fsr_temporal=args.fsr_temporal, fsr_jitter=args.fsr_jitter,
               timeout=args.timeout, start_frame=args.start_frame,
               config_base=args.config_base,
               overrides=tuple(args.overrides or ()))


def add_cfg_args(p: argparse.ArgumentParser, *, start_frame_required: bool = False) -> None:
    p.add_argument("--aa", choices=["off", "taa", "fsr"])
    p.add_argument("--size")
    p.add_argument("--frames", type=int, default=8, help="第 N 帧截图（默认 8，同 just smoke）")
    p.add_argument("--render-scale", type=float)
    p.add_argument("--clip", type=int)
    p.add_argument("--fsr-temporal", action="store_true")
    p.add_argument("--fsr-jitter", action="store_true")
    # 与 just smoke --set 完全同源（同一个 patch_lua 护栏：键命中 ≠ 1 即 FAIL）。
    # ⚠ 走 `just regress` 时引号会被 just 吃掉，字符串值要直连 `python3 tools/regress.py`。
    p.add_argument("--set", dest="overrides", action="append", default=None,
                   metavar="[FILE:]KEY=VALUE",
                   help="通用配置注入（可重复），作用在具名旗标之后；门控特性的 A/B 靠它开档")
    p.add_argument("--start-frame", dest="start_frame", type=int,
                    required=start_frame_required,
                   help="**精确帧号**采集（同 just smoke --start-frame，走 /shotburst "
                        "start_frame）：落帧不再随墙钟变，于是「地板」与「跨构建」比的都是"
                        "同一帧。不带它时地板含落帧不确定（实测出厂档 SSIM 低到 0.9974），"
                        "判据只能拦粗改动——需要分辨得出改动的档请加它，理由见模块 docstring 判据 6")
    # 与 just smoke --config-base 同源：qa 靶配置（VFX / 水面 / SSR 验收场景）的基准目录。
    p.add_argument("--config-base", type=Path, metavar="DIR",
                   help="配置基准目录（同 just smoke --config-base；缺省 = 仓库 configs/）。"
                        "qa/configs/* 的验收场景住在那里；两侧同源是判据前提")
    p.add_argument("--timeout", type=int, default=120)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(prog="regress", description=__doc__.splitlines()[0])
    ap.add_argument("--no-selftest", action="store_true",
                    help="跳过量具自检（只在你正在改自检本身时用）")
    sub = ap.add_subparsers(dest="mode", required=True)

    sub.add_parser("selftest", help="量具自检")

    p = sub.add_parser("floor", help="同一构建跑 N 次 = 噪声地板")
    add_cfg_args(p)
    p.add_argument("--runs", type=int, default=5)
    p.add_argument("--expect", help="文件 sha256 前缀（红线自己从文档抄，工具不存基线）")

    p = sub.add_parser("ab", help="同会话双构建 + 归因")
    add_cfg_args(p)
    p.add_argument("--ref", default="HEAD", help="基线 ref（默认 HEAD = 工作树 vs 已提交）")
    p.add_argument("--runs", type=int, default=3)
    p.add_argument("--expect", help="文件 sha256 前缀（对 A 侧核对）")

    p = sub.add_parser("burst", help="RPC 连拍 N 帧，量最小同相位周期")
    add_cfg_args(p)
    p.add_argument("--n", type=int, default=32)
    p.add_argument("--warmup", type=int,
                   help="连拍前先跑到第 N 帧。缺省按 aa 选：off=16，taa/fsr=1200"
                        "（时域历史是 α_long=0.01 的指数累积，**位级**收敛要上千帧；"
                        "预热不够会读出一个假的「周期不成立」，见 _default_warmup 的实测）")
    p.add_argument("--lag", type=int, help="显式判 lag-N 同相位逐位相同（债-46 出口 ①）")
    p.add_argument("--expect-period", type=int, help="顺带核对实测最小周期")

    p = sub.add_parser("raw", help="raw 附件面双构建门（每臂两跑 /readback → imgqa rawdiff）")
    add_cfg_args(p, start_frame_required=True)
    p.add_argument("--ref", required=True, help="基线 ref（必填；两侧各自 just build，同机同驱动）")
    p.add_argument("--attachments", required=True,
                   help="**必填**：逗号分隔的 debug 附件名（判哪些附件是测试对象）。"
                        "实测 split 门关档 12 枚配方见 docstring；名单来自 "
                        "raw_image::kRawReadbackOptionalAttachments 经引擎逐枚试")
    p.add_argument("--runs", type=int, default=2, help="每臂跑几次（rawdiff 固定 2，默认 2）")

    args = ap.parse_args(argv)
    if args.mode != "selftest":
        smoke.guard_flags(args.clip, args.aa, args.fsr_temporal, args.fsr_jitter)
        if args.start_frame is not None and args.start_frame < 1:
            raise RegressError(f"--start-frame 要 ≥ 1 的绝对帧号（引擎侧同口径：锚 = [1, 2^32)），"
                               f"收到 {args.start_frame}")
    return args


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        if args.mode == "selftest":
            selftest()
            return 0
        if not args.no_selftest:
            selftest(quiet=True)
        smoke.single_instance_or_die()
        if args.mode == "floor":
            return cmd_floor(args)
        if args.mode == "ab":
            return cmd_ab(args)
        if args.mode == "burst":
            return cmd_burst(args)
        if args.mode == "raw":
            return cmd_raw(args)
        raise RegressError(f"未知子命令 {args.mode}")
    except RegressError as exc:
        print(f"[regress] {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("[regress] 中断", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
