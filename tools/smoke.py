#!/usr/bin/env python3
"""agent 冒烟 / 截图一次性运行器（`just smoke` / `just shot` 的实现体，stdlib-only）。

**解决的痛点**（2026-10-03）：既有流程要手改 `build/kdx/configs/` 副本（headless /
一次性截图 / aa 档），跑完再手 `cp` 复原——配置于是有两个真相源，而"忘复原"是静默的。
引擎早有 `KDX_CONFIG_DIR`（契约见 `kdx/main.cppm` configDir 注释：只覆盖配置目录，
资产仍按 CWD 相对解析），本工具用它把一次性配置落到 `build/kdx/.smoke/`，
**全程不碰任何配置副本**，也就没有需要"复原"的状态。

同时把三机轮换下每次开工都要先问的事打在输出开头（省掉"我这台是哪台 / 跑的是新二进制吗"）：
主机与 GPU、DGC 选路、二进制与 SPV 新鲜度（**旧于源 = 直接拦下**，见下"陈旧产物"段）、git 现场，
以及 **build 副本是否已被手工改脏**（脏 = 点名并说明本次跑的是哪一份基准，绝不静默替用户选）。

判定口径：**冒烟 = 真出一帧**。两条子命令共用同一条路径（RPC `POST /shot` 出图 + `POST /quit`
干净退出），区别只在 PNG 留不留——于是"进程还活着"与"渲染链跑通了"不是两回事，也不靠超时
猜"该渲染完了吧"。
errors 计数抓 `[error]` 级日志行：引擎自身 error 与 VVL 的 VUID 都落这一级（severity
映射见 `kdx/utils.cppm` vulkanDebugCallback）。

陈旧产物（2026-10-19 起**默认拦下**，此前只 print 一行"注意"就照常出图报 PASS）：
SPV 旧于源、或二进制旧于 .cppm 源 ⟹ 跑引擎之前就 FAIL，**磁盘上不留那张误导人的图**。
改默认的直接原因是当天的一次假阴性：注入 shadow.slang 的临时哨兵让 shader 编译失败（构建
输出又被丢进 /dev/null），引擎加载的是旧 SPV，哨兵截图与正常渲染逐像素几乎相同——
"诊断没生效"伪装成"诊断跑过了、结论是没变化"。默认必须选"报错"而不是"提示"，因为拿
`just smoke` 当验收的人只会看最后一行与退出码；想"故意跑旧产物复现问题"用 `--allow-stale`
显式豁免（降级回提示，日志写明豁免了几条）。`--from-build` **不**隐含豁免：它换的是配置
基准，与产物新鲜度是两条互不相干的轴。二进制旧于 .slang / configs/*.lua 只提示不拦
（.slang 的产物是 SPV、已按 SPV 依赖清单单独核过；配置是启动时现读的，不重编也生效）。
判定本体在 `guard_freshness`（纯函数，selftest 用合成清单逐条驱动，同 verdicts 的拆法）。

采集通路（P0 截图通路收敛，`git:docs/截图通路收敛_plan.md` §3 工具侧 + `docs/测试时间成本.md` §0）：
出图从「配置驱动的自截自退」换成 **RPC `POST /shot` 出图 → `POST /quit` 退出**，
于是同一条 RPC 既出图也拿能力快照，进程模型由本工具掌握（不再"等引擎自己决定什么时候走"）。
三条口径：① 那个模式连同它的配置键已从引擎与配置里整条删除，staging 里**没有任何"截图开关"**——
出图名是 `/shot` 的**请求字段**，不在 lua；② `--size` 落点 = `headless_size`（创建期量，决定
交换链 extent = headless 的后缓冲尺寸；退役前的自截尺寸键对 headless 语义相同 ⟹ 逐位锚不必重立）；
③ `--frames N` 落点 = 「轮 `GET /state` 到 `frame >= N` 再收单」，`/shot` 成功后再取一次
`/state` 当能力快照（读到的就是被截那一帧附近的图）。
🔴 ③ 的落点**不是精确第 N 帧**，而是"看到 frame ≥ N 之后的**下一次收单**"。出厂静态档（`aa=off`、
无帧驱动运动）逐位等价已实测（第 8 帧与第 60 帧同哈希），但带时域历史（`aa=taa` / `aa=fsr` 时域、
`rtgi.realtime`）或 `spin` 的档，帧号本身就是画面的一部分——那类锚必须走 **`--start-frame N`**
（本工具 2026-11-06 接上的 `POST /shotburst {"start_frame": N}`；此前这段与 `--frames` 的 help 都
写着"走 /shotburst"却没有任何调用点传这个字段 = 指向不存在的口径，实测出厂实时档因此
连跑 6 次出 4 种哈希）。
⚠ 一条随之而来的口径变化：`--sync` 档的 **hazard 条数随进程存活帧数走**（旧路拍完即退、新路跑到
`/quit` 才退）——本机同一次构建实测 8 条 → 10 条，PASS/FAIL 不变（有 hazard 就红，零 hazard 才绿）。

能力判据的数据源（能力观测批 2，`git:docs/archive/能力观测_plan.md` §3.5/§5）：velocity / ssr /
ssr_trace / taa 的 RT、render scale、后缓冲尺寸、FSR 的 context/时域/抖动，全部读引擎
`GET /state` 的 JSON 回包（`render` / `capabilities` / `fsr` 三段），**不再从启动日志正则捞**。
为此本工具自动在 staging 里打开 `diagnostics.rpc`（替换原行，端口 = 临时空闲口）。
三条口径（计划 §5 写死的）：① 能力路径上缺键 = 错，不许 `.get(key, 默认值)` 将「来源坏了」
读成「没这个能力」；② 回包里整个段没了 ⟹ 判据必须红（selftest 有合成用例）；③ RPC 没起来 /
拿不到回包 ⟹ 直接 FAIL，**绝不回落去捞日志**——回落 = 两个来源，其中一个会悄悄赢。
日志行本身保留（人读日志是对的），但它不再是判据契约；`--sync` 的 no_vvl 核对、出图名核对、
设备/DGC 现场行仍读日志（它们不是渲染能力事实）。

同步验证档（`--sync`，2026-10-09）：在 `VK_LAYER_VALIDATE_SYNC=1` 下跑，VVL 的
`*_HAZARD detected` 落 `[error]` 级 ⟹ **hazard 天然计入 errors**，无需另设计数。
三条必须知道的坑：
  1. 本机 VVL 层清单自述 `validate_sync` **default = false**，而引擎只
     `setPEnabledLayerNames`（`kdx/vkinstance.cppm`）、项目无 `vk_layer_settings`
     ⟹ **不开这个 env 就等于同步验证从来没开过**（"VVL 常开"给人的一切安全感里，
     同步这一维是空的）。
  2. SDK 文档里那几个写法（`VK_LAYER_ENABLES=VK_ENABLE_SYNCHRONIZATION_VALIDATION`、
     `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`）在本机层清单里
     **不存在 = no-op**，照抄会得到"开了也抓不到"的假结论。
  3. 阳性锚点（**改完 barrier 相关代码后照此重验一次闸门本身**，别只信 errors=0）：
     把 `kdx/render_graph_impl.cppm` 的 `usageInfo(depthWrite).stage` 里的
     `Stage::eLateFragmentTests` 删掉（`cp` 备份，验完还原）→ `just build` →
     `just smoke --sync` **必须 FAIL**（阴影图 DSAO→SRO 报 WRITE_AFTER_WRITE）；
     还原 → 重新 `just build` → 必须回 PASS。闸门不红 = 开关漂了或本档没生效。

画面自检（债-141 工作包 2，2026-10-27）：出图后**必做**两条像素判据——① **钳位**：纯白
（R=G=B=255）≥ 10% ⟹ 这张图**零分辨力**，FAIL；纯黑（全 0）≥ 50% 同样零分辨力，但**只在
出厂交付档** FAIL、其余档出声不判（gbuf 直读图与合成靶的大片纯黑是设计态，逐条实测
→ `regress.clamp_state`）；② **曝光带**：Rec.709 亮度（sRGB 字节域）p50 ∈ [40, 75] 且
p95 ∈ [180, 250]，只在**出厂交付档**自动判（无 --set / --from-build / --config-base / 渲染
旗标 / `--gbuf`），带覆盖时只报不判，`--band` 强制判。为什么要它们：
2026-10-21 的 env faces 回落 SH 漏归一（×6.5e4）+ sRGB 当线性让出厂画面**整帧钳到白**，而
本工具只数 `[error]` 级日志行——**过曝不产生 error**，于是全白 8 天而 smoke/test/regress
全绿。两条判据互补而不是冗余：×2 曝光（原缺陷"2–4 倍过亮"的下界）纯白占比仍是 0.000% ⟹
钳位抓不到，只有带抓得到（实测 p50 94.9 > 75）；反过来钳到白的档（实测 `exposure=1000` ⟹
纯白 91.592%）在带只报不判时照样被钳位拦下，两条各守半边。
🔴 **钳位帧上"两档逐位相同"是假绿不是等价证据**（→ `git:docs/债140_跨驱动与上游取证.md` §8.1
「先问这张图有没有分辨力」），所以**白侧钳位对一切档生效**，`--set` 关掉不了它。
阈值与算子的单一来源在 `tools/regress.py` §2b（`clamp_stats` / `clamp_state` /
`resolvable` / `luma_percentiles`），本文件只做接线与判定，不复制第二个实现。

用法:
    python tools/smoke.py smoke [--from-build] [--frames N] [--timeout S] [--sync]
                                [--allow-stale]  # 陈旧产物默认拦下，见上"陈旧产物"段
    python tools/smoke.py shot  [--name NAME] [--size WxH]
                               [--from-build] [--frames N]
                               [--timeout S] [--sync] [--allow-stale]
    python tools/smoke.py shot  --config-base qa/configs/ssr_rig --name ssr_rig
                               # 用仓库里的靶配置出图（qa/configs/* 的既有目录同此用法）
    python tools/smoke.py shot  --name ext --set 'playground:profile="anchor_ext"'
                               # 仓库 configs/ 声明了 shader_playground：场景档/锚点由
                               # playground.lua 的 profile 决定（--set playground:profile=...，
                               # 或嵌套改写 profile 的 scene_profile）；未声明该子系统的 qa 配置
                               # 目录仍用 --set scene:scene_profile=...
    python tools/smoke.py shot  --name wetoff --set strength=0
                               # 通用配置注入（可重复，作用于 staging 的 runtime.lua；
                               # 键命中 ≠ 1 即 FAIL——湿面关消融档 / 参数扫描表复现）
    python tools/smoke.py shot  --name refcam --set camera:mode='"trackball"' \
                               --set "camera:position={ -0.07, 0.06, -0.02 }"
                               # 注入别的配置文件：`--set [FILE:]KEY=VALUE`，FILE ∈
                               # runtime|camera|scene|render_graph|diagnostics（缺省 runtime，
                               # 旧形态逐字不变）。护栏同 patch_lua：键命中 ≠ 1 即 FAIL
    python tools/smoke.py shot  --name gbuf3 --gbuf 3
                               # G-buffer 通道直读（N = 通道号，0 = albedo）。该档下引擎
                               # **忽略 --name**，出图名写死 screenshots/gbuffer_3.png
                               # ⟹ 本工具按那个名字核对（见下）。它**不进配置**：作为
                               # `POST /shot {"gbuf": 3}` 的字段发出去
                               # ⚠ 走 `just shot` 时值里的引号要**再逃一层**（just 把参数原样
                               # 拼进 shell 行、sh 再剥一次）：`just shot --name refcam --set
                               # 'camera:mode=\"trackball\"'`；带空格的值同理（`--set
                               # 'camera:position="{ 1, 2, 3 }"'`）。上面的 python 直调无此问题。

    python tools/smoke.py shot  --name x2 --set 'scene:exposure=2.0' --band
                               # 强制按曝光带判定（默认带覆盖时只报不判）⟹ 出厂曝光 ×2
                               # 实测 p50 94.9 > 75 ⟹ **带红**，退出码 1（灵敏度对照臂）
退出码: 0 = PASS · 1 = FAIL（前置不满足 / 陈旧产物且未 --allow-stale / 引擎非零退出 /
        有 error 级日志 / 没出图（`/shot` 没交图，或磁盘上没有那张文件）/ RPC 没起来、
        `/shot` 失败、`/quit` 后不退出 / 没拿到 /state 能力快照——能力判据不回落日志，
        见上"能力判据的数据源"段 / 画面零分辨力（钳位）/ 出厂交付档曝光带出界——
        见上"画面自检"段）。
自检: python3 tools/smoke.py --selftest   # 量具自检（无引擎、毫秒级；同 just regress selftest）
"""

from __future__ import annotations

import argparse
import contextlib
import io
import os
import platform
import re
import shutil
import socket
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD_KDX = ROOT / "build" / "kdx"
STAGING = BUILD_KDX / ".smoke"
LOG_PATH = BUILD_KDX / "smoke_run.log"
EXE_NAME = "kdx.exe" if os.name == "nt" else "kdx"
# configDir() 里必须齐的配置（少一个引擎就启动失败，见 main_impl.cppm loadAllConfigs）
CONFIG_FILES = ("subsystems.lua", "camera.lua", "scene.lua", "runtime.lua", "diagnostics.lua", "render_graph.lua", "shadow.lua", "sim.lua")
# `--set [FILE:]KEY=VALUE` 的目标文件白名单（批 15.2 子步 D1）。为什么要有这张表而不是
# "前缀是什么就打开同名文件"：拼错的目标（`--set camrea:mode=...`）会去 staging 里新建一个
# 没人加载的 camrea.lua ⟹ **静默不生效**，而 patch_lua 的"键命中 ≠ 1 即 FAIL"护栏在错误
# 的文件上照样能命中 0 次以外的形态（比如恰好同名）。白名单 + 配置文件清单同源才拦得住。
# 🔴 「同源」是**从磁盘派生**，不是手抄一份名单：本常量曾经手抄五个，configs/shadow.lua
# 落地时没人回来加它 ⟹ `--set shadow:mode=pcss` 一直撞在白名单上（批 N+1 实测：报
# 「目标文件 'shadow' 不在白名单」）。护栏一点没松——拼错的前缀磁盘上没有那个文件，照样 fail。
def set_targets() -> tuple[str, ...]:
    """`--set [FILE:]KEY=VALUE` 允许的目标文件 = 仓库 configs/ 里实际存在的 `*.lua`。"""
    names = tuple(sorted(p.stem for p in (ROOT / "configs").glob("*.lua")))
    if not names:
        fail(f"{rel(ROOT / 'configs')} 里一个 .lua 都没有——配置目录不对？"
             "（白名单从它派生，扫空 = 这条护栏已经空转）")
    return names


def fail(msg: str, *, say=print) -> None:
    """响亮失败——本工具的价值就在"没跑成要说清为什么"，绝不静默返回 0。

    `say` 只换**输出通道**（`verdicts` 把它接到注入的 sink 上，selftest 才不会拿一堆
    FAIL 刷屏），判定语义一个字不动：**首条失败即 `exit(1)`**。
    """
    say(f"[smoke] FAIL: {msg}")
    sys.exit(1)


def tail(log: str, n: int = 15) -> str:
    """日志尾部（失败时直接贴出来，省一次"再去打开日志看"）。"""
    return "\n".join("  " + ln for ln in log.splitlines()[-n:])


def rel(path: Path) -> str:
    """仓库相对显示路径；仓库外的路径原样显示（报错信息自己不许先崩）。"""
    try:
        return path.relative_to(ROOT).as_posix()
    except ValueError:
        return str(path)


def check_prereq() -> Path:
    """前置：构建产物与运行资源齐备（缺了直接指路，不让引擎去报模糊错）。"""
    exe = BUILD_KDX / EXE_NAME
    if not exe.is_file():
        fail(f"找不到 {exe.relative_to(ROOT)}——先 just build")
    shaders = BUILD_KDX / "generated_shaders"
    if not any(shaders.glob("*.spv")):
        fail("build/kdx/generated_shaders/ 下没有 spv——先 just build")
    if not (BUILD_KDX / "configs" / "log_level.json").is_file():
        fail("build/kdx/configs/log_level.json 缺失（日志器按 CWD 读它）——先 just build")
    return exe


def single_instance_or_die() -> None:
    """单实例纪律（并行实例互相遮挡合成，画面与帧率双双失真——见 kdx-verify 测量纪律）。"""
    if os.name == "nt":
        return  # 无 pgrep；tasklist 解析留到有需求再做（宁缺不假实现）
    if subprocess.run(["pgrep", "-x", EXE_NAME], capture_output=True).returncode == 0:
        fail("已有 kdx 进程在跑——先等它退出（pgrep -x kdx），并行跑出来的东西不可信")


def stale_shaders() -> list[str]:
    """SPV 陈旧清单（复用 shader_dep_check 生成的 spv→源闭包清单 = 既有单一真相源）。

    与 imgqa `checkShadersFresh` 同判据：任一源比 spv 新 = 引擎将跑陈旧着色器。
    清单缺失**报问题而不是跳过**——跳过会被读成"着色器是新的"。
    """
    manifest = BUILD_KDX / "shader_deps.txt"
    if not manifest.is_file():
        return ["shader_deps.txt 缺失（随 shader_dep_check 生成）——先 just build"]
    stale: list[str] = []
    for line in manifest.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split()
        spv = BUILD_KDX / "generated_shaders" / cols[0]
        if not spv.is_file():
            continue
        spv_t = spv.stat().st_mtime
        for dep in cols[1:]:
            src = ROOT / dep
            if src.is_file() and src.stat().st_mtime > spv_t:
                stale.append(f"{cols[0]} 旧于 {dep}")
                break
    return stale


def stale_binary() -> list[str]:
    """引擎二进制是否落后于源（返回清单，**处置在 `guard_freshness`**：.cppm 拦、其余只提示）。

    截前 5 条给人看，但排序**把 .cppm 放最前**：guard_freshness 的"拦"就吃这份清单，
    按字母序 configs/*.lua 恒排在 kdx/ 前——改配置不重编是常态，五个槽位可能被无害条目
    占满，把真正要拦的 .cppm 挤出清单 = 拦截静默失效（写拦截时推出来的洞，就地堵掉）。
    """
    exe_t = (BUILD_KDX / EXE_NAME).stat().st_mtime
    newer = [
        src.relative_to(ROOT).as_posix()
        for pat in ("kdx/**/*.cppm", "kdx/**/*.slang", "configs/*.lua")
        for src in ROOT.glob(pat)
        if "generated" not in src.parts and src.is_file() and src.stat().st_mtime > exe_t
    ]
    return sorted(newer, key=lambda p: (not p.endswith(".cppm"), p))[:5]


def guard_freshness(stale_spv: list[str], stale_src: list[str], *,
                    allow_stale: bool, say=print) -> None:
    """陈旧产物检查：SPV 旧于源 / 二进制旧于 .cppm 源时**默认拦下**，跑引擎之前就不出图。

    为什么从"只 print 一行注意"改成 FAIL（2026-10-19 事故）：往 shadow.slang 注入的临时哨兵
    用了 Slang 没有的写法，shader 编译失败而构建输出被丢进了 /dev/null——SPV 停在旧版，
    哨兵截图与正常渲染逐像素几乎相同，"诊断没生效"伪装成"诊断跑过了、结论是没变化"。
    旧行为里这条信息只值一行没人看的"注意"，末尾照样打 `结果: PASS`、rc=0。
    拦在跑引擎**之前**（而不是跑完再报）还有第二层意义：磁盘上不会留下那张误导人的图。

    哪些条目算"会让本次运行失效"，哪些只提示：
      · 陈旧 SPV 全部算——引擎按名字加载 build 里的 spv，源比它新 = 跑的不是这份源编出来的
        着色器；"清单读不到"也算（stale_shaders 把它做成一条返回，跳过会被读成"着色器是新的"）。
      · 二进制早于 .cppm 源算——二进制里就是没有那次改动，同一个病。
      · 二进制早于 .slang / configs/*.lua **不算**：.slang 的产物是 SPV（上面已按 SPV 自己的
        依赖清单核过，编译成功则 SPV 新、失败则已红在这里）；配置是引擎启动时从 staging
        现读的，改配置不需要重编——拿它拦人 = 逼人跑无意义的 just build。

    `--from-build` 不隐含豁免：它换的是**配置基准**（跑 build 副本的调试现场），与产物新不
    新鲜是两条互不相干的轴；诊断现场恰恰更怕旧 SPV。豁免必须是显式的 `--allow-stale`，
    让"我在跑旧产物"在命令行与日志里都看得见。

    输入是两份**清单**（main 读好磁盘传进来）——本函数自己不碰磁盘/时钟，selftest 才能用
    合成清单逐条驱动（同 verdicts / guard_flags 的拆法）。
    """
    for note in stale_spv:
        say(f"[smoke] 注意（陈旧 SPV）: {note}")
    if stale_src:
        say(f"[smoke] 注意（二进制早于源，先 just build？）: {', '.join(stale_src)}")
    fatal = [f"陈旧 SPV：{n}" for n in stale_spv] + \
            [f"二进制早于源：{p}" for p in stale_src if p.endswith(".cppm")]
    if not fatal:
        return
    if allow_stale:
        say(f"[smoke] --allow-stale 豁免（{len(fatal)} 条）：只提示不拦——本次跑的产物比源旧，"
            "出的图不能当作「改动生效」的证据")
        return
    shown = "；".join(fatal[:3]) + ("…" if len(fatal) > 3 else "")
    fail(f"陈旧产物（{len(fatal)} 条：{shown}）——本次会加载旧的 SPV/二进制，出的图分不清"
         "「什么都没变」和「改动没生效」，故不出图直接拦下。先 just build；确实要跑现有产物"
         "（例如复现旧问题）加 --allow-stale", say=say)


def git_state() -> str:
    """git 现场（短 hash + 是否脏）——冒烟/截图结论要能对上某个现场。"""
    try:
        commit = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
                                capture_output=True, text=True, timeout=5).stdout.strip()
        dirty = subprocess.run(["git", "-C", str(ROOT), "status", "--porcelain"],
                               capture_output=True, text=True, timeout=5).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return "git 不可用"
    return f"{commit or '?'}（工作区脏）" if dirty else (commit or "?")


def dirty_build_copy() -> list[str]:
    """仓库 configs/ 与 build 副本内容不一致的项（副本 = 手工调试现场 = 双源实况）。"""
    src_dir, dst_dir = ROOT / "configs", BUILD_KDX / "configs"
    if not dst_dir.is_dir():
        return []
    diff = [f.name for f in sorted(src_dir.glob("*"))
            if f.is_file() and (not (dst_dir / f.name).is_file()
                                or (dst_dir / f.name).read_bytes() != f.read_bytes())]
    diff += [f.name + "（仅副本有）" for f in sorted(dst_dir.glob("*"))
             if f.is_file() and not (src_dir / f.name).is_file()]
    return diff


def _split_value_comment(rest: str) -> tuple[str, bool, str]:
    """把 `=` 右侧拆成 (值, 有尾逗号, 同行注释)——引号外的 `--` 才算注释起点。

    值里可以带逗号（`{ 1280, 720 }`），所以不能拿逗号当值的终止符，只能先剥注释、
    再剥**最外层**尾逗号。
    """
    quote = ""
    value, comment = rest, ""
    for i, ch in enumerate(rest):
        if quote:
            if ch == quote:
                quote = ""
        elif ch in "\"'":
            quote = ch
        elif rest.startswith("--", i):
            head = rest[:i].rstrip()
            # 注释前的空白回填给注释（否则 `8,  -- 注` 会变成 `3,-- 注`，diff 变脏）
            value, comment = head, rest[:i][len(head):] + rest[i:]
            break
    value = value.rstrip()
    has_comma = value.endswith(",")
    return (value[:-1].rstrip() if has_comma else value), has_comma, comment


def _lua_block_span(text: str, block: str,
                    scope: tuple[int, int] | None = None, *,
                    missing_ok: bool = False) -> tuple[int, int] | None:
    """返回 `block = { … }` 块的 (内容起点, 块尾 `}` 位置)。命中 0 或多处 = 报错。

    只数花括号配对，不解析 lua（配置里 `{` 只出现在表构造里；真出现字符串内花括号会算错，
    那种形态由"子键命中次数"护栏兜住——算错区域后子键多半命中 0 次，直接红，不会静默）。
    @param scope 限定搜索区间 (起, 止)。**多层键的下钻就这么传**：`rtgi.denoise.slow_history`
        先在整份文件里定位 `rtgi = {`，再把区间传进来、只在那段里找 `denoise = {`。
        不给 = 全文（= 单层键的既有行为，逐字不变）。区间化之后"命中恰好 1 次"这条护栏
        查的是**父块之内**的唯一性，比全文唯一性强：两个不同的父块里各有一个 `denoise`
        不再互相顶掉（那是运气，不是护栏——patch_lua 文档里 `--set enable=true` 的同课）。
    @param missing_ok 块整个缺席时返回 None 而不是报错（读回用：配置档允许最小快照，
        「缺块 = 引擎回落默认」是合法事实）；命中多处、块没配对仍报错（有块但读不懂 ≠ 没这个块）。
    """
    lo, hi = scope if scope is not None else (0, len(text))
    rx = re.compile(rf"^[ \t]*{re.escape(block)}[ \t]*=[ \t]*\{{", re.M)
    hits = list(rx.finditer(text, lo, hi))
    where = "" if scope is None else f"（在区间 {lo}..{hi} 之内，即**上一层块里**）"
    if len(hits) != 1:
        if missing_ok and not hits:
            return None
        fail(f"配置里块 `{block} = {{` 命中 {len(hits)} 次（须恰好 1 次）{where}"
             f"——配置格式变了？同步改 tools/smoke.py，别让它静默不生效")
    start = hits[0].end()
    depth = 1
    for i in range(start, hi):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return start, i
    fail(f"配置里块 `{block} = {{` 没找到配对的 `}}`{where}")
    raise SystemExit  # 不可达，fail 已 exit


def _lua_key_rx(child: str, inline: bool) -> re.Pattern:
    """键的匹配式（patch_lua 与读回 lua_config_value 共用，别让两处各长一条式子）。

    inline = 父块是**单行子表**（`ssr = { enabled = true }`）：作用域从 `{` 之后到 `}` 之前，
    行锚定式子的 `^` 会匹配作用域 0 号位 ⟹ 只改首键、把兄弟键连 `}` 一起吃掉的旧 bug。
    普通多行块走行锚定式子。
    """
    if inline:
        # 前缀 `[{},]?` 与后缀 `[,}]?` 都是**可选**的：块作用域从 `{` 之后开始、到 `}` 之前
        # 结束 ⟹ 第一个键前面什么都没有、最后一个键后面也没有分隔符。
        # 值式子只吃标量——单行块里再嵌一层表（`{ a = { 1, 2 } }`）本工具不支持，那种键要改
        # 请先把配置改成多行形态（切在逗号处会写出坏 lua，引擎解析期就炸，不会静默）。
        return re.compile(
            rf"([{{,}}]?[ \t]*){re.escape(child)}[ \t]*=[ \t]*([^,}}\n]*)([ \t]*)([,}}]?)")
    return re.compile(rf"^([ \t]*){re.escape(child)}[ \t]*=[ \t]*+(.*)$", re.M)


def _locate_lua_key(path: Path, text: str, key: str, *,
                    missing_ok: bool = False) -> tuple[re.Match, bool, int] | None:
    """按 patch_lua 的路径规则定位键，返回 (匹配, 是否单行子表, 作用域起点)。

    读（lua_config_value）与写（patch_lua）共用本函数：两处各写一条定位式子，迟早对同一份
    配置给出不同的「那个键」。missing_ok = 键或父块整个缺席时返回 None；其余畸形照旧 fail。
    """
    parts = key.split(".")
    child = parts[-1]
    lo, hi = 0, len(text)
    for name in parts[:-1]:      # 段段下钻；每层各自要求块名在该区间内唯一命中
        span = _lua_block_span(text, name, (lo, hi), missing_ok=missing_ok)
        if span is None:
            return None
        lo, hi = span
    scope = text[lo:hi]
    inline = bool(parts[:-1]) and "\n" not in scope
    hits = list(_lua_key_rx(child, inline).finditer(scope))
    if len(hits) != 1:
        if missing_ok and not hits:
            return None
        blockPath = ".".join(parts[:-1])
        where = f"块 `{blockPath}` 内的键 `{child}`" if blockPath else f"键 `{key}`"
        fail(f"{rel(path)} 里{where}命中 {len(hits)} 次（须恰好 1 次）"
             f"——配置格式变了？同步改 tools/smoke.py，别让它静默不生效")
    return hits[0], inline, lo


def patch_lua(path: Path, key: str, value: str) -> None:
    """换掉 lua 表里 `key = <值>` 的值（保留尾逗号与同行注释）。

    不走 `dofile` 重序列化：配置 VM 只装 lua_cpp 的 Lib::None（无 dofile/require），
    且重序列化会丢注释。
    键命中 0 次或多于 1 次 = **报错**而不是静默不改——拼错键的失效形态最坏（看着改了、
    引擎看着读了、判据看着在跑，其实跑在默认值上）。行首必须是键名（`headless_size`
    不会被 `size` 命中）。

    **嵌套键用点号**（`meshlet.assets`）：先定位 `meshlet = {` 块，再在块内匹配 `assets`。
    为什么必须有它：新门一律是嵌套块（`meshlet`/`wet`/`fsr`/`taa`/`ssr`），而裸子键
    `assets` 能不能命中，取决于别的块有没有恰好同名的键——**那是运气不是护栏**
    （2026-10-12 实测：`--set enable=true` 当时唯一命中 meshlet 块，加第二个 `enable`
    就变成"命中 2 次"红，或更坏：静默改到别人的键）。裸键仍可用（旧调用逐字不变）。

    **多层用段段下钻**（`rtgi.denoise.slow_history`，2026-11-17）：`rtgi = {` → 在那段里
    找 `denoise = {` → 在那段里匹配 `slow_history`。为什么必须有它：`rtgi.denoise` 那四枚
    是这批要扫的**全部**旋钮，扫参走 `--set` 而 `--set` 走本函数——不支持两层就覆写不到，
    而"改配置要重编译"这件事刚被本刀消灭，不能再被工具捡回来。
    🔴 每一层的唯一性都由 `_lua_block_span` 自己守（命中 ≠ 1 即 FAIL），所以"下钻"不放松
       任何一条既有护栏；`rtgi.denoise` 这种**两层块**在引擎侧的键表里也登记了表名一条
       （`kRuntimeKeys`），拼错的子键会被未知键 lint 喊出来（`declaresNestedKeys` 2026-11-17
       修过两层的前缀判据，那边修的是引擎、这里修的是工具，同一件事的两半）。
    """
    text = path.read_text(encoding="utf-8")
    m, inline, offset = _locate_lua_key(path, text, key)
    child = key.split(".")[-1]
    # 🔴 少写引号的值 = **静默空操作**，比键名拼错更坏。`--set shadow:mode=pcss` 写进 lua 是
    # `mode = pcss`，pcss 是个未定义全局 = nil，解析器按「缺键回落默认」处理 ⟹ 引擎照跑默认档、
    # patch_lua 的「键命中 ≠ 1」护栏全绿、smoke 报 PASS errors=0，而**量的是默认档**。判据 =
    # 原值是带引号字符串而新值是裸标识符 ⟹ 几乎必然是漏引号（真要写裸值，自己把引号写全）。
    if inline:
        oldRaw, comma, comment = m.group(2).strip(), "", m.group(3) + m.group(4)
        a, b = offset + m.start(), offset + m.end()
        new_line = f"{m.group(1)}{child} = {value}{comment}"
    else:
        oldRaw = _split_value_comment(m.group(2))[0].strip()
        a, b = offset + m.start(), offset + m.end()
        _, comma, comment = _split_value_comment(m.group(2))
        new_line = f"{m.group(1)}{child} = {value}{',' if comma else ''}{comment}"
    newRaw = value.strip()
    if oldRaw[:1] in {'"', "'"} and newRaw[:1] not in {'"', "'"}:
        fail(f"{rel(path)} 的键 `{child}` 原值是**字符串**（{oldRaw}），而 --set 给的是裸值 "
             f"{newRaw!r} ⟹ 写进 lua 是 `{child} = {newRaw}`，那是个未定义全局 = nil = 回落默认，"
             f"配置改了但引擎读不到（静默空操作）。要字符串值请带引号：--set '{child}=\"{newRaw}\"'")
    path.write_text(text[:a] + new_line + text[b:], encoding="utf-8")


def patch_or_append_lua(path: Path, key: str, value: str) -> None:
    """键**在场**走 patch_lua 的「替换原行、命中 ≠ 1 即 FAIL」护栏；键**整个缺席**是合法
    形态（qa/configs/* 冻结靶配置 = 最小快照，有的没写 `rpc_port`，引擎读默认值），
    此时把键**追加到 return 表末尾**。

    位置是语义：Lua 后写的键赢 ⟹ 追加在表尾 = 本行说了算；往表前面追加会被配置里
    先写的同名键盖掉（静默不生效，正是本工具要消灭的形态）。键在场但格式坏（命中 0/多次）
    仍由 patch_lua 红掉——宽容只给「整个没这个键」，不给「有键但读不懂」。
    """
    text = path.read_text(encoding="utf-8")
    if re.search(rf"^[ \t]*{re.escape(key)}[ \t]*=", text, re.M):
        patch_lua(path, key, value)
        return
    if "}" not in text:
        fail(f"{rel(path)} 里既没有键 `{key}` 也找不到 return 表的 `}}`——不是本工具认识的 lua")
    i = text.rindex("}")
    path.write_text(text[:i] + f"    {key} = {value},  -- 注入 by tools/smoke.py（批 2 RPC 快照）\n"
                    + text[i:], encoding="utf-8")


def split_set(item: str) -> tuple[str, str, str]:
    """把 `--set` 的一项拆成 (目标文件 stem, 键, 值)。

    形态 `[FILE:]KEY=VALUE`，FILE 缺省 = runtime（批 15.2B 的旧形态 `--set KEY=VALUE` 逐字
    不变）。FILE 只准是 `set_targets()`（= 仓库 configs/ 里实际存在的 .lua）之一——不在白名单
    里的前缀（`camrea:` 拼错）会去新建一个引擎根本不加载的文件，护栏再严也是在错误的文件上严。

    值里带冒号是合法的（`--set runtime:url="http://x"`），所以判"这是不是前缀"的条件是
    **冒号左侧不含 `=`**：含 `=` 说明冒号在值里，整项按无前缀处理。
    """
    head, sep, rest = item.partition(":")
    target = "runtime"
    if sep:
        if head in set_targets():
            target, item = head, rest
        elif "=" not in head:
            fail(f"--set 的目标文件 {head!r} 不在白名单 {set_targets()}"
                 f"（不带前缀 = 打 runtime.lua；键名以 configs/<文件>.lua 本体为准）")
    key, eq, value = item.partition("=")
    if not eq or not key.strip():
        fail(f"--set 要 [FILE:]KEY=VALUE 形态，收到 {item!r}（VALUE 允许带空格/引号，KEY 不允许）")
    return target, key.strip(), value


def set_value(overrides: list[str] | None, target: str, key: str) -> str | None:
    """`--set` 注入里 `[target:]key` 的**最后一个** VALUE（没注入 = None）。

    「最后一个」= 与 patch_lua 的作用顺序同口径：`--set` 逐条后写者赢（见 stage_configs
    末尾那个循环），护栏读到的必须是真正落到配置里的那一次。lua 字符串值的引号剥掉
    （`'"taa"'` → `taa`），比较方不必再记两种写法。
    """
    found = None
    for item in overrides or []:
        t, k, v = split_set(item)
        if t == target and k == key:
            found = v.strip().strip('"').strip("'")
    return found


def lua_bool(path: Path, key: str) -> bool:
    """读一份 lua 配置里**非注释**的 `key = true/false`（键缺省 = False）。

    与 `set_switch_on` 的分工：那一枚问 **`--set` 覆写**，本函数问**配置基准**（staging 副本）。
    两者都算"请求了这扇门"——2026-11-19 出厂把 `rtgi.denoise_shape` 转默认 true 后，只问覆写
    会把默认配置的 velocity 附件读成"门关不拢"（smoke 实测红在 velocity 反向判据）。
    `key` 只用于顶层/唯一键（`denoise_shape`）；嵌套键请先用 `patch_lua` 的路径规则定位。
    """
    for line in path.read_text(encoding="utf-8").splitlines():
        code = line.split("--", 1)[0]
        name, sep, value = code.partition("=")
        if sep and name.strip() == key:
            return value.strip().rstrip(",").lower() in {"true", "1"}
    return False


def set_switch_on(overrides: list[str] | None, target: str, key: str) -> bool:
    """`--set` 有没有把某个布尔开关打开（VALUE ∈ {true, 1}，大小写不敏感）。

    🔴 **为什么"门关不拢"类反向判据必须问这一句**：`--ssr` 这类**具名旗标**只是配置的一条来路，
    `--set ssr.enabled=true` 是另一条**等价**来路（低频/一次性臂
    走它，见 `--set` 的 help）。反向判据若只看具名旗标，就会在「用 --set 开的门」上把
    **门开**读成**门关不拢**——批 N+1 实测四条全部中招：`--set ssr.enabled=true` /
    `--set velocity_field=true` / `--set aa="taa"` / `--set aa="fsr"`（最后这条还是被
    隐含依赖 velocity_field 撞的；⚠ 其中 velocity_field 那条已随债-129 S2.5-C 撤并，
    上面是当时的实测记录）。护栏反过来咬自己人时，唯一的绕行办法就是手改配置副本，
    而那正是本工具的立项目标里点名要消灭的双源。
    """
    return (set_value(overrides, target, key) or "").lower() in {"true", "1"}


# ── staging 后配置事实的读回（期望判据的唯一来源）────────────────────────────────
# 为什么要读 staging 而不是重推 argv：`--config-base` 里自带的值（对齐档的
# `ssr.enabled = true` / `aa = "taa"`）不在 argv 里。判据从 argv 重推就会把**正确行为**
# 报成「门关不拢」（实测：对齐档不加 --ssr 时 ssr 反向判据 FAIL，而图里两个 ssr 附件都在）。
# staging 是引擎真正读的那份副本（config-base + 具名旗标 + --set 已按 stage_configs 的顺序
# 合并完），读它就是读事实，且合并顺序只有一处实现。

def lua_config_value(path: Path, key: str) -> str | None:
    """读 lua 配置里 `key` 的**最终**标量原值（字符串带引号原样返回；点号 = 段段下钻）。

    None = 文件/父块/键整个缺席 = 引擎回落默认（配置档允许最小快照，缺键不是错）。
    定位与 patch_lua 共用 `_locate_lua_key` ⟹「写进去的那个键」与「读回来的那个键」
    不可能分家。命中多次 / 块没配对等畸形照旧 fail（有键但读不懂 ≠ 没这个键）。
    """
    text = path.read_text(encoding="utf-8")
    hit = _locate_lua_key(path, text, key, missing_ok=True)
    if hit is None:
        return None
    m, inline, _ = hit
    return m.group(2).strip() if inline else _split_value_comment(m.group(2))[0].strip()


def lua_string(path: Path, key: str) -> str | None:
    """配置字符串键的裸值（剥引号；缺键 = None = 引擎默认）。"""
    raw = lua_config_value(path, key)
    if raw is None:
        return None
    return raw.strip().strip('"').strip("'")


def lua_switch(path: Path, key: str) -> bool:
    """配置布尔开关的生效值（缺键 = False = 引擎默认关）。

    与 `lua_bool` 的分工：`lua_bool` 是逐行扫描、只适合顶层且文件里唯一的键（历史调用点
    `denoise_shape`，对齐档里该键重复出现两次同值，逐行版取首个）；本函数走 patch_lua 的
    定位器（支持嵌套、重复键当场红），给「staging 后的生效事实」用。
    """
    return (lua_config_value(path, key) or "").strip().lower() in {"true", "1"}


def png_size(path: Path) -> tuple[int, int] | None:
    """读 PNG 头拿真实宽高（stdlib，不引图像库）。判据用途见调用处注释。"""
    with open(path, "rb") as f:
        head = f.read(24)
    if len(head) < 24 or head[:8] != b"\x89PNG\r\n\x1a\n" or head[12:16] != b"IHDR":
        return None
    return int.from_bytes(head[16:20], "big"), int.from_bytes(head[20:24], "big")


def stage_configs(from_build: bool,
                  size: tuple[int, int] | None, render_scale: float | None,
                  aa: str | None = None,
                  clip: int | None = None,
                  fsr_temporal: bool = False, fsr_jitter: bool = False,
                  ssr: bool = False,
                  config_base: Path | None = None,
                  overrides: list[str] | None = None,
                  rpc_port: int | None = None) -> None:
    """把一次性配置铺进 staging 目录并打好运行模式键（每次重建，跑完不残留可复原状态）。

    🔴 这里**只写创建期量**（headless / 尺寸 / 图形态类门）。出图本身不在这写：
    截图通路收敛后 `file` / 帧号 / gbuf 通道都是 `POST /shot` 的**请求字段**
    （见 `run_engine`），写进 lua 就是"配置里写了、没人读"的空开关。
    """
    if config_base is not None and from_build:
        fail("--config-base 与 --from-build 互斥（前者已经指定了基准目录）")
    if config_base is not None and not config_base.is_dir():
        fail(f"--config-base {config_base} 不是目录")
    base = config_base if config_base is not None else \
        ((BUILD_KDX / "configs") if from_build else (ROOT / "configs"))
    if missing := [f for f in CONFIG_FILES if not (base / f).is_file()]:
        # 不用 relative_to(base)：--config-base 允许指到仓库外，那时它会抛 ValueError
        # 而不是报出"缺哪几个文件"这条真正有用的信息。
        fail(f"配置基准 {base} 缺 {missing}")
    shutil.rmtree(STAGING, ignore_errors=True)
    STAGING.mkdir(parents=True)
    for f in base.iterdir():
        if f.is_file():
            shutil.copy2(f, STAGING / f.name)
        elif f.is_dir():
            # 场景档 configs/scenes/<name>.lua 必须跟着基准目录一起进 staging，否则工厂档的
            # 场景档（声明 shader_playground 时由 playground profile 的 scene_profile 决定；
            # 未声明的 qa 目录仍读 scene.lua 的 scene_profile）在 staging 里找不到档而启动失败
            # （响亮失败是正确方向，但那是拷漏了该拷的东西，不是验证目标）。dirs_exist_ok
            # 容忍同名目录（这里每次重建 STAGING）。
            shutil.copytree(f, STAGING / f.name, dirs_exist_ok=True)

    runtime = STAGING / "runtime.lua"
    patch_lua(runtime, "headless", "true")
    # 这里**没有**任何"截图开关"要关或要开：配置驱动的一次性自截模式连同它的键已整条删除
    # （`git:docs/截图通路收敛_plan.md` §3），出图只由 RPC `/shot` 触发 ⟹ staging 里既没有要关的键、
    # 也没有要补的键（留一段"键在场就关掉"的兼容代码 = 让工具继续念一个引擎已经不读的键名）。
    if size:
        # `--size` 的落点 = `headless_size`（创建期量，决定交换链 extent = headless 后缓冲尺寸）。
        # 退役前的自截尺寸键对 headless 的语义与它相同（都是"后缓冲就是这个尺寸"），
        # 所以逐位锚不必重立。
        patch_lua(runtime, "headless_size", f"{{ {size[0]}, {size[1]} }}")
    if render_scale is not None:
        # 越界值不在这里挡：引擎侧 clampRenderScale 是口径的唯一权威，工具重复实现一遍
        # = 两处规则漂移的机会。工具只负责**事后核对实际生效值**（见 main 里的核对）。
        patch_lua(runtime, "render_scale", repr(float(render_scale)))
    if ssr:
        # 批 15.1 前半：屏幕空间反射。同为创建期量（决定图里有没有 ssr pass；15.3B 起 =
        # trace + apply 两个）。键 = ssr 块里的 enabled（行首键名全文件唯一，唯一性由
        # patch_lua 自守）。
        # 🔴 键必须是**嵌套形态** `ssr.enabled`：裸 `enabled` 曾在 runtime.lua 里全文件唯一，
        # 但 `93bf945`（RTGI 批 1 刀 3a）加了 `rtgi.enabled` 之后命中 2 次 ⟹ `--ssr` 当场失效
        # （patch_lua 自守唯一性、FAIL 出声，没静默改错，这点它对；错的是把不变量寄托在
        # "文件里恰好没人用这个键名"上）。同一条教训 2026-10-12 就写进 patch_lua 文档了
        # （「那是运气不是护栏」），只是这个调用点当时没跟着改。
        patch_lua(runtime, "ssr.enabled", "true")
    # ── 抗锯齿三态（批 14.6）：一个槽位取代旧的 taa.enabled × fsr_upscaler 两个布尔 ──
    if aa:
        patch_lua(runtime, "aa", f'"{aa}"')
    if aa == "fsr":
        # FSR 的两枚调参**总是显式写**：配置文件出厂值是 true/true（= 设计点），而工具的
        # 每个臂必须是**自己写出来的那个配置**——不写键 = 拿出厂默认 = 想量纯空间却静默跑成
        # 时域+抖动（静默换臂）。旗标缺省 = false = 纯空间臂（EASU+RCAS，vendor 每帧 reset、
        # 无历史 ⟹ 按构造无鬼影）；时域臂 = --fsr-temporal（+ --fsr-jitter 才是设计点，
        # 守卫在下面）。速度场不用这里打开：aa=fsr 时**引擎解析期隐含打开**（唯一置重点在
        # applyAaKey；velocity_field 键已随债-129 S2.5-C 撤并，工具不再替引擎补依赖）。
        patch_lua(runtime, "temporal", "true" if fsr_temporal else "false")
        patch_lua(runtime, "jitter", "true" if fsr_jitter else "false")
    # ── 历史裁剪档位 ──
    # 为什么要有这个旗标：**红线 B 的定义本身就是「aa=taa + clip_mode = N」**，没有它
    # 每次重立基线都得手改**仓库** configs/scene.lua —— 而那正是「改了副本/源不会自动复原」
    # 这类静默状态的来源。键的唯一性由 `patch_lua` 自己守（命中 ≠ 1 即报错）。
    if clip is not None:
        patch_lua(STAGING / "scene.lua", "clip_mode", str(clip))
    # ── RPC 通道（能力观测批 2 拿快照 + P0 起还**出图**）：门必须开，否则本次跑没有采集通路 ──
    # 🔴 **替换原行**（`rpc = false,` → `rpc = true,`）而不是往表前面追加键：Lua 后写的键赢，
    # 追加 = 静默不生效（rpc_endpoints_live.py 同款坑位注释）。端口换临时空闲口：常驻实例 /
    # imgqa harness 用的是 8788，撞口时引擎只降级关 RPC（不崩），smoke 会因拿不到回包 FAIL
    # 并点名 bind 失败这个原因——按硬规则 3，宁可响也不回落捞日志。
    # 作用在 `--set` 之前 = 显式注入仍可盖掉本工具（`--set diagnostics:rpc=false` 的代价是
    # 本次跑 FAIL 在「拿不到 /state 回包」，失效方向是响，不是静默）。
    if rpc_port is not None:
        diagnostics = STAGING / "diagnostics.lua"
        patch_or_append_lua(diagnostics, "rpc", "true")
        patch_or_append_lua(diagnostics, "rpc_port", str(rpc_port))
    # ── 通用配置注入（`--set [FILE:]KEY=VALUE`，可重复；批 15.2B 起键，批 15.2 D1 加文件前缀）──
    # 具名旗标只覆盖高频臂；低频/一次性扫描（湿面六旋钮、将来的 ssr 18 臂扫描表复现）
    # 不该每加一枚键就长一条旗标。键唯一性护栏 = patch_lua 本体（命中 ≠ 1 即 FAIL，
    # 拼错键不会被读成"改了"）。作用在**全部具名旗标之后** = 显式 --set 覆盖具名档
    # （后写者赢，可预测）。前缀缺省 runtime；带前缀是为了参考机位（camera.lua 三键联动）
    # 与 shadow/scene 这类**必须跨文件**的一次性臂——以前只能手改 configs 副本，
    # 而"改了副本不会自动复原"正是本工具立项目标里点名要消灭的双源。
    for item in overrides or []:
        target, key, value = split_set(item)
        # 这里**不再有任何特例**：G-buffer 直读曾是一枚 `--set diagnostics:` 下的采集参数（被半路
        # 截走、不写进 lua），随一次性自截模式一起删除后它的正当形态就是具名旗标 `--gbuf N`
        # （→ `POST /shot {"gbuf": N}`）。旧拼写现在会走到 patch_lua，被它"键命中 ≠ 1 即 FAIL"
        # 的既有护栏红掉——写错的人听见响声，而不是静默少一个臂。
        patch_lua(STAGING / f"{target}.lua", key, value)


def engine_env(syncval: bool) -> dict[str, str]:
    """引擎运行环境：配置目录**恒**指向本工具的 staging。

    🔴 外部设的 `KDX_CONFIG_DIR` 在这里会被**忽略**，且现在会**出声**（以前是静默覆盖）。
    原因是本工具把「配置基准 + `--set` 注入」铺进 staging 后再注入引擎；外部值若生效，
    `--set` 就白写了。两条正路：

      - 要基于别的配置目录跑冒烟/截图 → `--config-base <目录>`（它就是"staging 从哪儿铺"的开关）。
      - 要不经本工具直接开引擎（窗口模式）→ 那才轮得到 `KDX_CONFIG_DIR=<目录> ./kdx`，
        因为**环境变量是引擎自己的契约**（`kdx/main_startup.cppm` 的 getenv），
        `--config-base` 只是本工具在它上面包的一层。

    实测踩过的坑：`KDX_CONFIG_DIR=<某目录> just shot` 看着生效，截到的其实是默认出厂场景
    （日志会打「配置 : 基准=仓库 configs/」）——静默覆盖最容易导致错误归因。
    """
    external = os.environ.get("KDX_CONFIG_DIR")
    if external:
        print(f"[smoke] 注意：忽略外部 KDX_CONFIG_DIR={external}；本工具恒用 staging "
              f"{STAGING}，换配置基准请走 --config-base", file=sys.stderr)
    env = dict(os.environ, KDX_CONFIG_DIR=str(STAGING))
    if syncval:
        env["VK_LAYER_VALIDATE_SYNC"] = "1"
    return env


def pick_rpc_port() -> int:
    """挑一个此刻空闲的临时端口给 RPC（出图 + 能力快照同一条通道）。

    不用固定 8788：那是常驻实例与 imgqa harness 的口径端口，撞口时引擎只 warn 着降级关
    RPC（`debug_rpc: bind 失败` 是 warn 不是 fail）——对 smoke 就是「既没图也没回包」，
    与其赌谁先占，不如每次要一个刚空出来的。
    """
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


# `/quit` 之后给引擎的收尾时间（profilerDump / 设备销毁）。为什么不像旧路径那样用总 timeout：
# 那时"退出"是判据本身（llm 拍完就该自己走），超时说明截图链路没通；现在退出是**采集的收尾**，
# 帧都画完了、图都写完了，30s 还不退就是真卡住，继续等只是把人挂在终端上。
QUIT_GRACE_S = 30


class CaptureError(RuntimeError):
    """RPC 采集通道的失败（端口没起来 / 帧没到 / `/shot` 失败 / `/quit` 后不退）。

    为什么是异常而不是直接 `fail()`：**失败路径也必须把引擎进程收走**。`fail()` 就地
    `exit(1)`，Popen 的子进程就被留在地上（并行红线：残留实例让下一次跑的画面与日志来自
    两个进程）。所以采集层抛、`run_engine` 在收尸之后再出声。
    """


def rpc(port: int, path: str, body: dict | None = None,
        timeout: float = 30.0) -> dict:
    """一次 RPC 调用；协议本体 = `tools/regress.py::_rpc`，本函数只换个异常类型。

    🔴 **不在这里再写一份 urlopen**：RPC 端点（`/state` `/shot` `/quit` `/shotburst`）的
    HTTP 形状、错误码到异常的映射在仓库里有两份实现就会漂成两种协议（imgqa 的 C++ 客户端
    已经是第三份，那是设备侧的无奈；Python 侧没有这个理由）。
    """
    import regress  # 延迟 import：循环 import 的理由 → image_verdict 的注释
    try:
        return regress._rpc(port, path, body, timeout=timeout)
    except regress.RegressError as exc:
        raise CaptureError(str(exc)) from exc


def capture_exact_frame(port: int, shot_file: str, start_frame: int,
                        timeout: int, say=print) -> str:
    """`/shotburst {"start_frame": N, "n": 1}` 出一张**钉在绝对帧号 N** 的图，落到 `shot_file`。

    为什么走 scratch 目录再 move：`/shotburst` 的出图名是引擎定的 `<prefix><序号>.png`
    （`kdx/debug_rpc_exec_impl.cppm`），而 `--name foo` 的契约是 `screenshots/foo.png`。
    在引擎侧为「n=1」加一条命名特例 = 把工具的形状需求写进引擎；这里收在工具侧。

    🔴 **回包的 `startFrame` 必须回显成 N 才算数**：引擎在锚已过时回 409（不静默退回相对），
    但"登记成功、回显了别的帧号"这种形态只能靠核对回包抓到。回显不核对 = 拿一张不知道
    第几帧的图当逐位锚，正是本函数要解决的问题本身。
    """
    scratch = STAGING / f"burst_exact_{port}"
    scratch.mkdir(parents=True, exist_ok=True)
    for stale in scratch.glob("*.png"):
        stale.unlink()  # 上一次的残留会被当成这次的产物
    say(f"[smoke] RPC 127.0.0.1:{port} 就绪 ⟹ POST /shotburst start_frame={start_frame} "
        f"n=1 → {shot_file}")
    res = rpc(port, "/shotburst",
              {"n": 1, "start_frame": start_frame, "dir": str(scratch), "prefix": "f"},
              timeout=max(60, timeout))
    echo = res.get("startFrame")
    if echo != start_frame:
        raise CaptureError(f"/shotburst 回包 startFrame={echo!r} ≠ 请求的 {start_frame} ⟹ "
                           "这张图不知道是第几帧的，不能当逐位锚")
    files = res.get("files") or []
    if len(files) != 1:
        raise CaptureError(f"/shotburst n=1 却交了 {len(files)} 张：{files}")
    got = Path(files[0])
    if not got.is_absolute():
        got = BUILD_KDX / got
    if not got.is_file():
        raise CaptureError(f"/shotburst 说写了 {got}，磁盘上没有")
    dest = BUILD_KDX / shot_file
    dest.parent.mkdir(parents=True, exist_ok=True)
    got.replace(dest)
    return shot_file


def run_engine(exe: Path, timeout: int, syncval: bool, port: int, frames: int,
               shot_file: str, gbuf: int | None = None, start_frame: int | None = None,
               say=print) -> tuple[int, str, float, dict | None, str | None]:
    """跑引擎到「RPC 出一张图 + 取一次 `/state` + `/quit` 干净退出」。

    `start_frame` 给了就走 **精确帧号采集**（`/shotburst {"start_frame": N, "n": 1}`），
    此时 `frames` 不再参与采集口径（见 ②b 那段注释：两者问的是两个问题）。

    返回 (退出码, 合并输出, 墙钟秒, `/state` 回包|None, `/shot` 回包里的 file|None)。
    `syncval = True` 时置 `VK_LAYER_VALIDATE_SYNC=1`（VVL 同步验证在本机的唯一有效开关，
    理由与"哪几个写法是 no-op"见模块 docstring 的同步验证段）——env 语义与迁移前逐字不变。
    采集任一步失败 ⟹ 先收尸（`/quit` → wait → kill）再贴日志尾部 `fail()`，
    **不留进程**；退出码 / 超时 / 错误语义与迁移前逐条相同（干净 FAIL，不静默）。

    进程模型（P0 截图通路收敛，替代旧的「配置驱动的自截自退 + `subprocess.run` 等自退」）：

        Popen → 等 RPC 端口 → 轮 /state 到 frame >= frames → POST /shot
              → GET /state（能力快照）→ POST /quit → wait

    两处不显然的时序，都是引擎侧契约（`kdx/debug_rpc_exec_impl.cppm`）：
    ① 端口在**帧循环之前** bind（`wireDebugRpc` 先于 `renderSystem`），所以"端口通了"
       不等于"有帧边界"——`/state` 在帧边界兑现，没到就 504，那是「还没到时候」；
    ② `/shot` 是**跨帧**的：本帧收单、本帧 drawFrame 回读、下帧帧首结算才写盘应答
       （引擎侧 10s 超时），所以它的 timeout 不能按普通 HTTP 的毫秒级预期给。
    """
    import regress  # 延迟 import：循环 import 的理由 → image_verdict 的注释
    env = engine_env(syncval)
    started = time.monotonic()
    deadline = started + timeout
    state: dict | None = None
    reply: str | None = None
    err: str | None = None
    rpc_alive = False  # 端口起来过吗（决定收尸时 /quit 发不发得出去）
    # stdout 落文件而不是 PIPE：PIPE 版要有人持续读，而我们忙着轮 RPC，日志一填满管道缓冲
    # 引擎就卡 write（帧边界停摆 ⟹ /state 504，判据自己制造超时）。
    with open(LOG_PATH, "w", encoding="utf-8", errors="replace") as logf:
        # 用绝对路径而不是 `./kdx.exe`：Windows 的 CreateProcess 不做 POSIX 的
        # 「相对路径按 cwd 解释」，`./` 前缀会直接 WinError 2（cwd=BUILD_KDX 只设
        # 子进程工作目录，不参与可执行文件解析）。
        proc = subprocess.Popen([str(exe)], cwd=BUILD_KDX, env=env,
                                stdout=logf, stderr=subprocess.STDOUT)
        try:
            # ① 等 RPC 端口（起不来 = 本次既没图也没能力快照，直接判死，不回落捞日志）
            try:
                regress._wait_rpc(port, proc, secs_left(deadline), log_hint=rel(LOG_PATH))
                rpc_alive = True
            except regress.RegressError as exc:
                raise CaptureError(f"RPC 端口没起来：{exc}") from exc
            # ② 采集分两条通路，问的是两个问题：
            #  ②a `frames`（默认）= **轮询到 frame ≥ N 再收单**（2ms 轮询的理由见
            #     regress._wait_frame 的 poll 参数注释）。🔴 落点 = "看到 frame ≥ N 之后的
            #     **下一次收单**"，不是精确第 N 帧：静态档逐位等价（第 8 帧 = 第 60 帧实测同哈希），
            #     带时域历史的档因此**跨进程不可复现**（实测：出厂实时 RTGI 档连跑 6 次出 4 种哈希）。
            #  ②b `start_frame` = **绝对帧号锚点**（债-89，`/shotburst {"start_frame": N}`）。
            #     `/shot` 的收单帧号取决于请求落在帧首钩子前还是后（= 墙钟），而 burst 的"下一张"
            #     由帧首结算钩子自己登记 ⟹ 首张保证落在第 N 帧。锚已过 = 409（引擎**不静默退回
            #     相对**），所以"复现了"与"根本没到那一帧"两种情况不会混成一种。
            #     实测（2026-11-06）：出厂实时 RTGI + RTAO 档在 start_frame=64 下多次独立进程
            #     逐位相同（转正那一代 `40fc6a8d96c18496…` 三次；同日噪声修复后
            #     `a7f66306a94ffb6e…` 两次）⟹ 时域档**照样能立逐位锚**，只要钉住帧号。
            if start_frame is not None:
                reply = capture_exact_frame(port, shot_file, start_frame,
                                            secs_left(deadline), say)
            else:
                try:
                    frame = regress._wait_frame(port, frames, proc, secs_left(deadline),
                                                poll=0.002, tolerant=True)
                except regress.RegressError as exc:
                    raise CaptureError(f"没跑到第 {frames} 帧：{exc}") from exc
                say(f"[smoke] RPC 127.0.0.1:{port} 就绪，frame={frame} ⟹ POST /shot {shot_file}"
                    + (f" gbuf={gbuf}" if gbuf is not None else ""))
                # ③ 出图。gbuf 档引擎**忽略 file**、写死 screenshots/gbuffer_N.png
                #    （writeCapturePng），名字核对由调用方按回包的 file 做（见 verdicts）。
                body = {"file": shot_file}
                if gbuf is not None:
                    body["gbuf"] = gbuf
                reply = rpc(port, "/shot", body, timeout=60).get("file")
            # ④ 能力快照**出图之后**再取：判据问的是"这张图的图长什么样"，出图前取会读到
            #    启动早期某一帧的图（迁移前正是这样——/state 抢在自截之前，实测 frame=2）。
            state = rpc(port, "/state", None, timeout=30)
        except CaptureError as exc:
            err = str(exc)
        except OSError as exc:  # 端口/进程层面的意外（含引擎已死后连接被重置）
            err = f"{type(exc).__name__}: {exc}"
        # ⑤ 收尸：/quit → 等退出（超宽限就 kill）。**成功与失败路径都走这里**，所以收尸的
        #    失败不覆盖 err（err 是因、收尸是果；两个都有就都报出来）。
        quit_err = quit_and_wait(proc, port, rpc_alive)
        code = proc.returncode if proc.returncode is not None else -1
    log = LOG_PATH.read_text(encoding="utf-8", errors="replace")
    secs = time.monotonic() - started
    if err or quit_err:
        print(f"[smoke] 日志尾部：\n{tail(log)}")
        why = err or quit_err
        extra = f"（另有：{quit_err}）" if err and quit_err else ""
        # 内层消息（regress 的 RPC 报错）自己就带日志路径，别再贴一遍同一条尾巴。
        where = "" if rel(LOG_PATH) in why else f"——日志 {rel(LOG_PATH)}"
        fail(f"RPC 采集失败：{why}{extra}{where}", say=say)
    return code, log, secs, state, reply


def secs_left(deadline: float) -> int:
    """距离 deadline 还剩几秒（**至少 1**：0 会让下游的等待一上来就判超时）。"""
    return max(1, int(deadline - time.monotonic()))


def quit_and_wait(proc: subprocess.Popen, port: int, rpc_alive: bool = True) -> str | None:
    """`POST /quit` 后等进程退出；返回错误消息（None = 干净退出），**任何情况都不抛**。

    `/quit` 失败不直接算失败：引擎可能已经自己退了（崩溃），那时真正的判据是退出码
    （`verdicts` 的 `code != 0` 那条），这里再报一次是同一条错的两个影子。

    `rpc_alive = False`（端口就没起来过）⟹ **跳过 /quit**、只给 5s 收尾：那条命令发不出去，
    等满 QUIT_GRACE_S 只是把一次已经定性为失败的跑再拖 30 秒。
    """
    grace = QUIT_GRACE_S
    if rpc_alive:
        with contextlib.suppress(Exception):  # 拒连 / reset = 进程已经没了，交给 wait 去定性
            rpc(port, "/quit", {}, timeout=10)
    else:
        grace = 5.0
    try:
        proc.wait(timeout=grace)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        return (f"{'POST /quit 后' if rpc_alive else 'RPC 没起来、直接收尾时'}"
                f" {grace}s 没退出（已 kill）——先 pgrep -x kdx 清残留再重跑（并行红线）")
    return None


def count_severities(log: str) -> tuple[list[str], list[str]]:
    """数 error / warning 级日志行（**不打印**，给只要计数不要现场的工具用）。

    severity 映射见 `kdx/utils.cppm` vulkanDebugCallback：引擎自身 error 与 VVL 的 VUID
    都落 `[error]`。拆出来是为了让 `tools/regress.py` 复用同一口径——两处各写一遍
    `"[error]" in ln` 迟早漂成两个判据。
    """
    return ([ln for ln in log.splitlines() if "[error]" in ln],
            [ln for ln in log.splitlines() if "[warning]" in ln])


def gpu_of(log: str) -> str:
    """启动日志里的实际渲染 GPU（三机轮换，任何读数都要绑机器）。"""
    m = re.search(r"Selected rendering GPU: (.+?) \(score=(\d+)\)", log)
    return f"{m.group(1)} (score={m.group(2)})" if m else "未取到（引擎没走到选设备？）"


def caps_of(log: str) -> str:
    """设备 mesh/task 能力 + DGC `graphicsIndirect` —— 四机矩阵那类能力表的**唯一现读口**。

    🔴 文档只准写"现读口 = `just smoke` 的本行 / 启动日志 `Mesh/task device caps` 行"，
    **不准把数值抄进文档**：换机器就漂（三机轮换 + `run-igpu/dgpu/intel` 强制换设备），
    而漂了的能力列会被下一个会话当权威读。

    数值本体 = `kdx/utils.cppm::logMeshTaskDeviceCaps`（选完设备**无条件**打，与配置门无关，
    描述的是引擎**实际选中**的那台）；`graphicsIndirect` 取自 `DGC path:` 行（三条分支都带）。
    """
    m = re.search(r"Mesh/task device caps: (.+)", log)
    if not m:
        return "未取到（旧构建没有 caps 行？引擎没走到选设备？）"
    caps = m.group(1).strip()
    g = re.search(r"DGC path: device='[^']*' graphicsIndirect=(\S+)", log)
    return f"{caps} graphicsIndirect={g.group(1) if g else '未取到'}"


def parse_size(text: str | None) -> tuple[int, int] | None:
    """`--size` 解析（WxH）。给 regress 复用，免得两处对同一旗标有两种宽容度。"""
    if not text:
        return None
    m = re.fullmatch(r"(\d+)\s*[xX]\s*(\d+)", text.strip())
    if not m:
        fail(f"--size 要 WxH 形态，收到 {text!r}")
    return int(m.group(1)), int(m.group(2))


def guard_flags(clip: int | None, aa: str | None, fsr_temporal: bool,
                fsr_jitter: bool, aa_eff: str | None = None, *, say=print) -> None:
    """旗标守卫（批 14.6 三态化后从三条收成两条）。

    单独成函数是为了 `tools/regress.py` 复用同一组守卫：守卫只在一处生效的话，
    绕过它的那条路就会静默量到一张与默认逐位相同的图，却报成「档位生效了」。

    `aa_eff` = 含 `--set aa=…` 之后的**实际** aa（后写者赢）。缺省回落到具名旗标
    （regress.py 的旧调用逐字不变）。不并这一条的话，`--set aa=fsr --fsr-temporal`
    这条**合法**组合会被守卫判成"空开关"拒掉——护栏反过来挡住了合法入口（同批修掉的
    四条反向判据是同一个病：只看具名旗标，认不出 `--set` 这条等价来路）。

    `say` 与 `verdicts` 同口径（只换输出通道、不改判定），selftest 才敢直接驱动它。
    """
    aa = aa_eff if aa_eff is not None else aa
    if clip is not None and aa != "taa":
        fail("--clip 必须配 --aa taa：TAA 不在图时 taa 段整个不进图，clip_mode 不被任何 "
             "shader 消费 ⟹ 这条旗标会静默量到一张与默认逐位相同的图，却报成「档位生效了」",
             say=say)
    if (fsr_temporal or fsr_jitter) and aa != "fsr":
        fail("--fsr-temporal/--fsr-jitter 是 aa=fsr 的子选项：其余态下 fsr 块调参没有"
             "消费者（引擎只在 aa=fsr 时才接 FSR），只开子选项 = 空开关（配置里写了、"
             "什么都没发生）", say=say)
    if fsr_jitter and not fsr_temporal:
        fail("--fsr-jitter 必须配 --fsr-temporal：时域档关着 ⟹ 没有历史重投影去抵消抖动"
             " ⟹ 量到的只是一张整体亚像素平移过的纯空间图（configs/runtime.lua fsr 块注释"
             "早写过这个坑）", say=say)


def report(log: str, *, say=print) -> tuple[list[str], list[str]]:
    """打印设备/选路现场，返回 (error 行, warning 行)。"""
    errors, warnings = count_severities(log)
    dgc = re.search(r"DGC path: device='[^']*'.*?-> (.+)", log)
    say(f"GPU    : {gpu_of(log)}")
    say(f"设备规格: {caps_of(log)}")
    say(f"DGC 路 : {dgc.group(1).strip() if dgc else '未取到'}")
    # 阳性锚点：headless 真生效了吗——否则本次跑的是一次交互窗，判据全废
    if "headless 模式" not in log:
        errors.append("[self-check] 日志缺 'headless 模式' 行——本次没跑在 headless 上")
    return errors, warnings


# ── 能力路径的严格取数（能力观测批 2 · 计划 §5 硬规则 1）─────────────────────────
# 一句话：这些函数**没有默认值可以掉**。正则时代「不中 = None = 与没这个能力塌成同值」，
# JSON 时代如果允许 `.get(key, 默认)`，字段改名（attachments → rts）就又塌回「没有附件」
# ——同一个病换个写法。缺键必须响，响的归因必须指到具体哪个键、实际有什么键。


def req_key(obj, key: str, what: str, *, say=print):
    """严格取 `obj[key]`：不是 dict 或缺键 = fail（缺键是错，不当「没有」读）。"""
    if not isinstance(obj, dict) or key not in obj:
        got = sorted(obj.keys()) if isinstance(obj, dict) else type(obj).__name__
        fail(f"{what} 缺键 {key!r}（实得 {got}）——缺键是错，不得当「没这个能力」读"
             "（能力观测批 2：字段改名必须响，静默 = 门关不拢的防线又死）", say=say)
    return obj[key]


def find_attachment(atts, name: str, *, say=print) -> dict | None:
    """在能力段 attachments 里按**精确名**找附件；None = 图里没有这张（这是合法事实）。

    「没有这张」合法、「这条 entry 坏了」不合法：非数组、条目缺 name 都当场 fail——
    静默跳过坏条目会让「名单整个没了」伪装成「什么都没开」。
    """
    if not isinstance(atts, list):
        fail(f"capabilities.attachments 应为数组，实得 {type(atts).__name__}"
             "——来源形状变了，判据不能猜", say=say)
    for a in atts:
        if not isinstance(a, dict) or "name" not in a:
            fail(f"capabilities.attachments 有条目缺 name 键（实得 {a!r}）"
                 "——按名匹配做不了就是来源坏了，不是没这个能力", say=say)
        if a["name"] == name:
            # S4.5：reserved = 预规划占位、本帧没有任何 pass 引用它。资源常驻 ≠ 特性开启，
            # 门关判据不能把它读成「这个能力开着」。被引用后引擎会去掉 reserved。
            if a.get("reserved", False):
                continue
            return a
    return None


def att_size(att, *, say=print) -> tuple[int, int]:
    """附件条目的 (width, height)——两键必在（schema：capabilityAttachment 无条件字段）。"""
    return (int(req_key(att, "width", f"附件 {att['name']!r} 条目", say=say)),
            int(req_key(att, "height", f"附件 {att['name']!r} 条目", say=say)))


def att_built(att, *, say=print) -> bool:
    """这张 RT 实际建了没有（rtBuilt 必在：判据只拿它问图属 offscreen 档，schema 保证该有）。

    旧判据吃的是「ensure 成功后的日志行」——行出现 ⟺ 建了。换成附件存在就算数会把
    「图里声明了但没建」读成开过；rtBuilt 缺键 = 改名，必须响。
    """
    return bool(req_key(att, "rtBuilt", f"附件 {att['name']!r} 条目", say=say))


@dataclass
class VerdictCfg:
    """`verdicts` 的输入面：main 从命令行派生后传入，selftest 直接构造合成档。

    🔴 刻意**不含** Path / 磁盘 / 时钟：截图在不在磁盘上、PNG 真实宽高由 main 读好后以
    `shot_exists` / `dims` 传进来——判据函数一碰磁盘，selftest 就得去造真图（更糟是造真引擎）。
    默认值 = 「默认档 + 全好」那份合成现场，用例只写它要改的那一两个字段；不这样写，
    26 条判据的用例会长成 26 份参数表，而参数表本身没人校验。
    """

    expect_file: str = ".smoke/probe.png"     # 该出现在磁盘上的出图名（相对 build/kdx）
    shot_exists: bool = True                  # 那张图真在磁盘上吗（main 读）
    # `POST /shot` 回包里的 `file`（引擎写盘后的**绝对路径**）。None = 没拿到回包。
    # 只有 gbuf 直读档拿它做判据（那一档引擎忽略请求里的 file、自己定名字 ⟹ "名字口径变了"
    # 只能问引擎）。普通档不核它：请求什么名字引擎就写什么名字，多一条判据只是多一个假红面。
    shot_reply: str | None = None
    dims: tuple[int, int] | None = None       # PNG 头里的真实宽高（读不到 = None）
    size: tuple[int, int] | None = None       # --size 请求值
    render_scale: float | None = None         # --render-scale 请求值
    ssr: bool = False                         # 生效的 ssr.enabled（config-base + 旗标 + --set 合并后）
    fsr_temporal: bool = False                # --fsr-temporal
    fsr_jitter: bool = False                  # --fsr-jitter
    clip: int | None = None                   # --clip（只进 TAA 读数行）
    sync: bool = False                        # --sync
    aa_eff: str | None = None                 # 生效的 aa（config-base + 旗标 + --set 合并后）
    overrides: list[str] | None = None        # --set 原样：反向判据要认这条等价来路
    gbuf: int | None = None                   # --gbuf N（None = 普通档，出图名 = --name 那个）
    log_rel: str = str(LOG_PATH.relative_to(ROOT))  # 报错里指的日志路径（常量，非输入）
    # /state 回包（能力判据的唯一数据源；main 在引擎活着时取好传入，selftest 构造合成档）。
    # None = 没取到 ⟹ 判据必须红（硬规则 3）——**没有**「拿不到就当能力都不在」的宽容档。
    # 与「刻意不含磁盘/时钟」不冲突：回包是 main 取好的纯数据，判据函数自己不碰网络。
    state: dict | None = None


def verdicts(code: int, log: str, cfg: VerdictCfg, *,
             say=print) -> tuple[list[str], list[str]]:
    """读引擎退出码 + 日志 + `/state` 回包做 PASS/FAIL 判定；任一判据不过 → `fail()` 退出。

    **为什么拆出来**（债-130①）：判据唯一的资产是「它还能不能看见东西」，而长在 main() 里的
    判据没有任何东西能驱动它——selftest 一度对它零条断言，「这 26 条 fail() 到底会不会红」
    只能靠读代码推理。拆成纯函数后 selftest 用合成日志逐条钉住（见 selftest 的判据段用例）。

    三条不变量，改判据前先读：
      1. **首条失败即退出**（fail = 说 + exit(1)）。🔴 不许改成「收集全部失败再一次性报」：
         后面的判据依赖前面的判据已经退出（能力段的 `render_grid` / `atts` 是严格取数成功后
         才用；`shot_reply` 也先归一成字符串才 `.endswith`——没回包走"名字不对"那条红，
         而不是 AttributeError）。
      2. 全部输入走 `cfg` 与参数——函数体不读 args / argv / 磁盘 / 时钟 / 网络（可测性的
         全部来源；`/state` 回包由 main 取好经 `cfg.state` 传进来）。
      3. 读数行经 `say` 输出（默认 print）；selftest 传 sink，免得污染回归输出。

    返回 (error 行, warning 行)：`errors` 非空本身就是**最后一条判据**（main 据此打
    `结果 : FAIL` 并返回 1），它不走 fail()，所以不能在这里丢掉。

    改判据要**两个方向**都留下证据：判据失效（改成不匹配 / 恒假）要有用例红，判据被放宽
    （削掉字面量 ⟹ 错误日志也打 ✓）也要有用例红——后者是假绿，只有近邻行能抓，见 selftest ⑭。
    """
    gbuf = cfg.gbuf  # gbuf 直读通道号（None = 普通档，出图名 = 请求 /shot 时给的那个）
    size = cfg.size  # --size 请求值（None = 随配置）

    errors, warnings = report(log, say=say)
    # 同步验证档的**生效**核对（同 render_scale/velocity 的纪律：请求 ≠ 生效）。这里能廉价
    # 抓到的静默失效只有一种，但恰好是最贵的一种：diagnostics.no_vvl = true 时引擎根本不
    # 启用验证层 ⟹ syncval env 再对也一条不报，errors=0 会被读成"同步干净"。启动日志的
    # "diagnostics:" 行只列非默认值（见 diagnostics_impl.cppm），故出现 no_vvl 即为 true。
    if cfg.sync:
        if re.search(r"diagnostics:.*no_vvl", log):
            fail("--sync 档下 no_vvl = true ⟹ 验证层没启用，syncval 等于没跑"
                 "（本档的 errors=0 不作数，改回 no_vvl = false 再测）", say=say)
        hazards = [ln for ln in log.splitlines() if "hazard detected" in ln]
        say(f"同步验证: hazard {len(hazards)} 条"
            + (f"（{hazards[0].split('hazard detected')[0].split('] ')[-1].strip()} …）"
               if hazards else ""))

    if code != 0:
        say(f"[smoke] 引擎退出码 {code}，日志尾部：\n{tail(log)}")
        fail("引擎非零退出", say=say)
    # 出图判据的数据源 = **磁盘上那个文件在不在**（`/shot` 交没交图，没有比它更近的口径）。
    # 🔴 迁移前这里还要求日志里有「截图已保存」行——那是引擎自截的产物，改走 RPC 后它不再发。
    # 少一条日志判据**不是弱化**：旧用例「日志说存了而磁盘上没有」钉的就是"日志行不等于文件在"，
    # 两条判据里真正承重的一直是磁盘这条；现在只剩它，失效方向仍是响（缺图 = FAIL）。
    if not cfg.shot_exists:
        say(f"[smoke] 日志尾部：\n{tail(log)}")
        fail(f"没拿到截图 {cfg.expect_file}——RPC /shot 没交图（引擎没走到帧边界？回读失败？"
             f"）——日志 {cfg.log_rel}", say=say)
    # gbuf 直读档的**出图名核对**：光"磁盘上有张 gbuffer_N.png"不够——它可能是上一次别的
    # 通道/别的尺寸留下的。核对 `/shot` 回包给的路径（writeCapturePng 的绝对路径）与按通道号
    # 推出的名字一致，才算这次注入真的落到了这张图上。
    if gbuf is not None:
        want = f"gbuffer_{gbuf}.png"
        reply = cfg.shot_reply or ""
        if not reply.endswith(want):
            fail(f"--gbuf {gbuf} 档下 /shot 回包的出图路径不是 {want}"
                 f"（回包：{reply or '没有 /shot 回包'}）"
                 " ⟹ 出图名口径变了，本工具的核对与 diffstruct 的 --gbuf 都会认错图", say=say)
        say(f"出图名 : {reply} ✓（与 --gbuf {gbuf} 一致）")

    for ln in errors[:5]:
        say(f"[smoke] ERROR 行: {ln.strip()}")
    if len(errors) > 5:
        say(f"[smoke] ...（其余 {len(errors) - 5} 条见日志）")
    # ── 能力快照取数（能力观测批 2：RT / render-scale / 后缓冲 / FSR 判据的唯一数据源）──
    # 🔴 硬规则 3：没回包 = 当场红，**绝不回落去捞日志**。旧判据的失效方向不对称（正向不中
    # 会 fail、反向不中条件为假静默通过），病根是「正则不中」与「能力不存在」塌成同一个值；
    # 回落 = 两个来源，其中一个会悄悄赢，比单一来源更糟。
    if cfg.state is None:
        fail("没拿到 /state 回包（RPC 没起来？diagnostics.rpc 被 --set 盖掉？端口被占 bind 失败？"
             "）——能力判据只吃这一个数据源，不回落捞日志（能力观测计划 §5 硬规则 3）", say=say)
    render = req_key(cfg.state, "render", "/state 回包", say=say)
    caps = req_key(cfg.state, "capabilities", "/state 回包", say=say)
    fsrSec = req_key(cfg.state, "fsr", "/state 回包", say=say)
    atts = req_key(caps, "attachments", "capabilities 段", say=say)
    # passes 段做**存在性**核对：判据不读它的内容，但回包契约里它在——缺键 = 来源坏，
    # 「整段被改名」必须在这里响，而不是等某条附件判据误报成「没这个能力」。
    req_key(caps, "passes", "capabilities 段", say=say)
    dims = cfg.dims  # PNG 真实尺寸：main 读好后传入（判据函数不碰磁盘）
    # 自证行：能力核对确实跑到了（读数进 sink，PASS 的现场里看得见数据源与帧号）。
    say(f"能力核对: frame={req_key(caps, 'frame', 'capabilities 段', say=say)}"
        f" attachments={len(atts) if isinstance(atts, list) else '形状异常'}"
        f" dirty={req_key(caps, 'dirty', 'capabilities 段', say=say)}（数据源 = RPC，非日志）")

    # 渲染网格 / 后缓冲 / 生效倍率（旧数据源 = `render scale = … → render WxH (swapchain WxH)`
    # 与 `Swapchain extent: WxH` 两条日志行；行保留给人读，判据吃 render 段）。
    scaleEff = float(req_key(render, "scale", "render 段", say=say))
    render_grid = (int(req_key(render, "renderWidth", "render 段", say=say)),
                   int(req_key(render, "renderHeight", "render 段", say=say)))
    backbuffer = (int(req_key(render, "windowWidth", "render 段", say=say)),
                  int(req_key(render, "windowHeight", "render 段", say=say)))
    # 后缓冲核对（普通档）：回读链路与交换链对不上 ⟹ 这张图不能当判据。
    # gbuf 直读档**跳过这一条**：它直读的是渲染网格上的 G-buffer RT，与后缓冲网格本来就
    # 可以不同（render_scale < 1 时必然不同），拿后缓冲判它 = 在合法档上误杀。改与渲染网格比，
    # 见下面 render_grid 处的核对。
    # headless 下 windowWidth/Height == 交换链 extent（都 = headless_size，无钳制档；smoke
    # 恒 headless——report() 的 'headless 模式' 行是这条前提的阳性锚）。旧判据以正则命中为
    # 条件（文案一改整条静默跳过），新判据恒核回包——这是加强，不是弱化。
    if gbuf is None and dims and dims != backbuffer:
        fail(f"截图尺寸 {dims[0]}x{dims[1]} ≠ 后缓冲 {backbuffer[0]}x{backbuffer[1]}"
             f"——回读链路与交换链对不上，这张图不能当判据", say=say)

    # render_scale 生效核对（批 14.3）。**必须核对而不是只打补丁**：patch_lua 只保证
    # "配置文件里改了"，不保证"引擎按它算了"（键名漂了 / 引擎读错表 / 被钳制）。一个
    # 静默跑在默认档上的 --render-scale 会把"0.5 档回归"做成"1.0 档回归"，而两者都绿。
    if cfg.render_scale is not None:
        if abs(scaleEff - cfg.render_scale) > 1e-6:
            fail(f"请求 --render-scale {cfg.render_scale} 引擎实际生效 {scaleEff}"
                 f"（合法区间 [0.25, 1.0]，越界会被钳制；非有限值回落 1.0）", say=say)
    # gbuf 直读档的尺寸判据换基准（上面跳过后缓冲核对的对应另一半）：G-buffer RT 与深度
    # **同网格**（渲染网格），diffstruct 的 --gbuf 又要求它与 A/B 两图同尺寸，所以这里必须
    # 真的等于渲染网格——不等就是采集错档（比如 render_scale 不是 1 的那一档）。
    if gbuf is not None and dims and dims != render_grid:
        fail(f"gbuf 出图 {dims[0]}x{dims[1]} ≠ 渲染网格 {render_grid[0]}x{render_grid[1]}"
             "——gbuf 直读的是渲染分辨率上的 G-buffer RT；要与差分对同尺寸请配 render_scale=1", say=say)
    # --size 在 gbuf 直读档**不是不核**，而是换个对象核：那张图量不到"后缓冲是不是这个尺寸"
    # （它不经过后缓冲），但渲染网格必须等于请求尺寸，否则 --size 被静默忽略也会一路绿。
    if gbuf is not None and size and render_grid != size:
        fail(f"请求 --size {size[0]}x{size[1]}，--gbuf 档的渲染网格却是 "
             f"{render_grid[0]}x{render_grid[1]}——--size 没生效"
              "（headless_size 被别处盖掉？它是创建期量，改完必须重开进程）", say=say)
    # velocity 生效核对（批 14.4；债-129 S2.5-C 撤并键后改由派生；第四刀起两条来源：
    # aa=fsr 或 rtgi.denoise_shape）。同 render_scale 的
    # 纪律：patch 只保证"配置里写了"，不保证"引擎按它建了 RT"。**反向同样要核**：默认档不该
    # 出现 velocity RT 行——出现了就说明门关不拢（图里多了一个 pass，而逐位不变红线单看截图
    # 未必抓得住）。
    # ── 「这扇门到底开没开」的统一口径 ──────────────────────────────────────────
    # 🔴 期望值只从**一份事实**来：main 在 staging 之后读出的生效配置（config-base 自带值 +
    # 具名旗标 + `--set` 按序合并），经 cfg.ssr / cfg.aa_eff 传进来。判据函数自己不许再从
    # argv 重推一遍：那会漏掉 config-base 里的 ssr.enabled=true / aa="taa"，把正确行为报成
    # 「门关不拢」（实测：对齐档不加 --ssr 时 ssr 反向判据 FAIL，而两个 ssr 附件都在）。
    # ③ 引擎解析期的**隐含依赖**仍在这里复刻：aa=fsr 隐含打开速度场（`deriveVelocityField`），
    # `rtgi.denoise_shape` 是**第二条**独立来源（去噪 temporal 要真 MV 重投影历史）。
    # 🔴 债-129 S2.5-C：velocity_field 键已撤并 ⟹ 本判据不读任何独立速度场键，只复刻引擎
    # 那两条来源（留一个能独立置真的字段 = 在工具层复刻刚删掉的不正交形态）。
    taaRequested = cfg.aa_eff == "taa"
    fsrRequested = cfg.aa_eff == "fsr"
    ssrRequested = cfg.ssr
    # 第二条来源 = denoise_shape：引擎的 `deriveVelocityField` 是 `aa=fsr || denoise_shape`
    # （RT 恒前置，`rtgi.enabled` 键已删 ⟹ 不再有「显式关掉 rtgi」的 profile）。
    denoiseOverride = set_value(cfg.overrides, "runtime", "rtgi.denoise_shape")
    # 🔴 覆写是**三态**：True/False 都以覆写为准，None 才回落到配置基准。原来的
    #   `set_switch_on(...) or lua_bool(...)` 只认"覆写成 true"，把 `--set rtgi.denoise_shape=false`
    #   读成"没覆写"⟹ 反向判据在显式关门时仍按开门算（2026-11-22 selftest 的「全好」档
    #   正是这么红的：夹具用 `rtgi.denoise_shape=false` 关门，判据却仍去读 staging 的出厂 true）。
    denoiseShapeRequested = (lua_bool(STAGING / "runtime.lua", "denoise_shape")
        if denoiseOverride is None else denoiseOverride.lower() in {"true", "1"})
    velRequested = fsrRequested or denoiseShapeRequested
    # velocity（旧数据源 = `velocity (RGBA16F…): WxH slot N` 行；新 = attachments 里名为
    # velocity 的条目）。旧行「出现 ⟺ ensure 成功建了」，新判据同口径：条目在**且 rtBuilt
    # = true** 才算建了；「条目在而 rtBuilt = false」是 JSON 才能分出的新事实，单独报。
    # 🔴 债-129 S3-C 的口径不变：引擎对「velocity 接不进图」是拒启动（走 `code != 0` 那条
    # fail，位置在本判据之前 ⟹ 不会装绿），本判据抓的是「装饰器静默没落图」。
    vel = find_attachment(atts, "velocity", say=say)
    if velRequested and vel is None:
        fail("请求 velocity（来源 = aa=fsr 或 rtgi.denoise_shape；无独立键/旗标）但能力段 attachments "
             "里没有 velocity 附件 ⟹ 装饰器静默没落图（配置键名漂了 / 装饰调用被删）", say=say)
    if velRequested and vel is not None and not att_built(vel, say=say):
        fail("请求 velocity、图里有 velocity 附件，但 rtBuilt = false ⟹ RT 实际没建。"
             "旧判据吃 ensure 成功后的行、行在 ⟺ 建了；把「声明了」当「建了」是弱化，不放行", say=say)
    if not velRequested and vel is not None:
        fail(f"两条来源都没请求（aa 非 fsr 且非 rtgi.denoise_shape）却见 velocity 附件"
             f"（rtBuilt={att_built(vel, say=say)}） ⟹ 门关不拢，"
             "「图里没有这个 pass」的逐位不变前提失效", say=say)
    # ssr 生效核对（批 15.1 前半；批 15.3 子步 B 起 = **两 RT 两 pass**）。旧数据源 =
    # `ssr (RGBA16F…)` 行（那是 apply pass 的 RT，**附件名 = ssr_applied**）与
    # `ssr_trace (RGBA16F…)` 行（附件名同名）；新 = attachments 两条目。
    # 双向纪律逐条不变：正向 = 门开必须 **trace 与 apply 两个附件都在且都建了**（只缺
    # 一个 = 半条链，图能跑但结果错，单条判据抓不住）；反向 = 门关一个都不许有——本判据
    # 的本体仍是「门开 = 门关逐位相同」，它依赖「门关 = 图里根本没有这两个 pass」，门关
    # 不拢时截图恰好也可能相同，画面判据抓不住，只有能力段能抓（旧版是"只有日志能抓"，
    # 批 2 起日志文案改了这条也不再静默死掉——这正是本次迁移的全部意义）。
    # 尺寸判据分档不变：apply = 渲染网格（消费者全在渲染网格上工作）、trace = 渲染网格
    # × 0.5 向下取整（口径 = C++ scaleRtExtent；能力段的 width/height 与执行器同一个
    # resolvedRtExtent 公式，rpc_endpoints_live 逐条对拍过两侧相等）。
    # 🔴 债-129 S3-C 的口径不变：「ssr: 图形态不支持」三条 skip 现在全部由装饰包装层抛
    # 异常拒启动（走 `code != 0`），本判据抓的是「静默没落图 / 只落一半」。
    ssrRt = find_attachment(atts, "ssr_applied", say=say)
    ssrTraceRt = find_attachment(atts, "ssr_trace", say=say)
    if ssrRequested and not (ssrRt and ssrTraceRt):
        fail("请求 ssr（--ssr 或 --set ssr.enabled=true）但能力段 attachments 里 trace/apply 附件不齐"
             f"（trace={'有' if ssrTraceRt else '无'}, apply={'有' if ssrRt else '无'}）"
             " ⟹ 装饰器静默没落图或只落了一半（配置键名漂了 / 装饰调用被删）", say=say)
    if ssrRequested and not (att_built(ssrRt, say=say) and att_built(ssrTraceRt, say=say)):
        fail("ssr 两附件都在，但至少一张 rtBuilt = false ⟹ RT 实际没建（旧判据吃 ensure 成功后"
             "的行、行在 ⟺ 建了；把「声明了」当「建了」是弱化，不放行）", say=say)
    if not ssrRequested and (ssrRt or ssrTraceRt):
        fail(f"默认档（ssr.enabled 关）却见 ssr 附件："
             f"{[a['name'] for a in (ssrRt, ssrTraceRt) if a]}"
             " ⟹ 门关不拢，「门开 = 门关逐位相同」的前提失效", say=say)
    if ssrRt and ssrTraceRt and att_built(ssrRt, say=say) and att_built(ssrTraceRt, say=say):
        ssrDims = att_size(ssrRt, say=say)
        if ssrDims != render_grid:
            fail(f"ssr(apply) RT {ssrDims[0]}x{ssrDims[1]} ≠ 渲染网格 "
                 f"{render_grid[0]}x{render_grid[1]}——apply 的消费者（tonemap/taa/ao_apply）"
                 "都在渲染网格上工作", say=say)
        traceGrid = (max(1, render_grid[0] // 2), max(1, render_grid[1] // 2))
        traceDims = att_size(ssrTraceRt, say=say)
        if traceDims != traceGrid:
            fail(f"ssr_trace RT {traceDims[0]}x{traceDims[1]} ≠ 半渲染网格 "
                 f"{traceGrid[0]}x{traceGrid[1]}（floor，口径 = scaleRtExtent）"
                 "——march 成本随像素数走，缩放口径错 = 成本账整个不对", say=say)
        say(f"SSR    : apply {ssrDims[0]}x{ssrDims[1]} = 渲染网格 ✓ / "
            f"trace {traceDims[0]}x{traceDims[1]} = 半网格 ✓")
    # aa=fsr 生效核对（批 14.5 的门 + 批 14.6 的槽位；数据源批 2 = /state 的 fsr 段）。
    # 同 velocity 的纪律：双向都要核。正向 = 门开必须「接起来了」或「门开着但接不起来」
    # （引擎自己判定的降级档）二者居一；反向 = 门关**usable 必须为 false**——FSR 是图外
    # compute，门关不拢时截图未必变（它的输出走 tonemap 色输入链，静止机位下未必看得见），
    # 只看画面会漏。
    # 「开门但接不起来」降级档（computeFsrUsable，main_scene）：🔴 债-129 S3-C 之后这条
    # 降级**只剩设备轴**（shader16Supported 是设备事实，§3.4.2 裁定它不进 compile 拒，
    # 否则同一份配置换台机器起不来，撞「工作机器不著书」）⟹ 本放行档**永久合法**。
    # 旧版放行条件 = 「真看到那条 warn」；warn 的产生条件是 gateOpen ∧ ¬usable（引擎代码
    # 里就这一个出处），fsr 段的 gateOpen × usable 就是那个事实本身——放行条件等价，
    # 只是不再怕文案改动。原因位（velocityDecorated / shader16 / 输入齐备）仍看启动日志。
    fsrGate = bool(req_key(fsrSec, "gateOpen", "fsr 段", say=say))
    fsrOn = bool(req_key(fsrSec, "usable", "fsr 段", say=say))
    if fsrRequested and not fsrOn:
        if fsrGate:
            say('FSR    : 门开着但接不起来（引擎判定 ¬usable）✓ 非错误 —— 原因位见启动日志'
                '「aa="fsr" 开门但接不起来」行（设备轴 shader16 是今天唯一可达来源）')
        else:
            fail("请求 --aa fsr 但引擎门没开（fsr.gateOpen = false）也没有 context"
                 " ⟹ 配置静默没生效（runtime.lua 键名漂了 / aa 被别处盖掉）", say=say)
    if not fsrRequested and fsrOn:
        fail("默认档（aa 不是 fsr）却构造了 FSR context（fsr.usable = true）"
             " ⟹ 门关不拢，「零构造零命令」的逐位不变前提失效", say=say)
    if fsrOn:
        # vendor 实收的两个尺寸：render 必须是**实际**渲染网格（vendor 的内部共享图按
        # maxRenderSize 定尺寸，填错 = dispatch 硬失败 FFX_ERROR_OUT_OF_RANGE）。
        # 这四键 schema 声明为「usable = true 必在」⟹ 这里缺键 = 来源坏，必须响。
        fsrRender = (int(req_key(fsrSec, "renderWidth", "fsr 段（usable=true 必在）", say=say)),
                     int(req_key(fsrSec, "renderHeight", "fsr 段（usable=true 必在）", say=say)))
        fsrUp = (int(req_key(fsrSec, "upscaleWidth", "fsr 段（usable=true 必在）", say=say)),
                 int(req_key(fsrSec, "upscaleHeight", "fsr 段（usable=true 必在）", say=say)))
        if fsrRender != render_grid:
            fail(f"FSR render={fsrRender[0]}x{fsrRender[1]} ≠ 渲染网格 "
                 f"{render_grid[0]}x{render_grid[1]}", say=say)
        say(f"FSR: context 就绪 render={fsrRender[0]}x{fsrRender[1]} "
            f"upscale={fsrUp[0]}x{fsrUp[1]} ✓")
    # aa=taa 生效核对。同 velocity/FSR 的纪律：双向都要核。旧数据源 = `taa (RGBA16F):
    # WxH out slot N / hist slot M` 一行报两个槽（ensureTaaSlots 两张 RT 一起建、一起打
    # 行）；新 = attachments 里 taa_out 与 taa_hist **两条目**（同生同建，正向要求两条都
    # 在，等价于旧「那一行在」）。
    # 反向这条尤其值钱：**出厂默认是 aa="off"**（`configs/runtime.lua`），而红线 A
    # （`fdece9d0…`）就是那张图。若哪天门关不拢、taa pass 悄悄进了图，红线 A 的含义就变了
    # —— 而单看截图未必发现（TAA 开也可能只改时域不改这一帧）。
    # taaRequested 的口径见上面「这扇门到底开没开」的统一口径（`--set aa="taa"` 也算开）。
    taaOut = find_attachment(atts, "taa_out", say=say)
    taaHist = find_attachment(atts, "taa_hist", say=say)
    if taaRequested and not (taaOut and taaHist):
        fail("请求 --aa taa 但能力段 attachments 里 taa_out/taa_hist 不齐"
             " ⟹ TAA pass 静默没进图（runtime.lua 键名漂了 / taa plan 的图形态判据变了）", say=say)
    if taaRequested and not (att_built(taaOut, say=say) and att_built(taaHist, say=say)):
        fail("taa_out/taa_hist 都在图里，但至少一张 rtBuilt = false ⟹ RT 实际没建"
             "（旧判据吃 ensure 成功后的行、行在 ⟺ 建了）", say=say)
    if not taaRequested and (taaOut or taaHist):
        fail(f"默认档（aa 不是 taa）却建了 taa 附件：{[a['name'] for a in (taaOut, taaHist) if a]}"
             " ⟹ 门关不拢，红线 A（出厂默认图）的含义已失效", say=say)
    if taaOut and taaHist and att_built(taaOut, say=say) and att_built(taaHist, say=say):
        say("TAA  : taa_out / taa_hist 已建 ✓"
            + (f"  clip_mode={cfg.clip}" if cfg.clip is not None else ""))
    # fsr 时域调参生效核对。**必须读「生效」而不是「请求」**：fsr 段的 temporalEffective
    # 是引擎实际接上的档位（= usable ∧ 互斥裁决通过），temporalConfig 是配置键原值——
    # "静默换臂"的引擎侧版本就藏在这两者的差里（旧版藏在「日志行 vs 配置」的差里）。
    # 批 14.6 三态之后「TAA 在图 = true 且 temporal 请求开」已不可能同时成立（aa 一个槽位），
    # 所以这里判关只可能是：usable 假（🔴 债-129 S3-C 后**只剩设备轴** shader16）/ 没请求。
    # 🔴 两条判据的口径**故意不对称**，别"顺手统一"（逐条不变）：
    #   正向只认具名旗标 `--fsr-temporal`（guard_flags 已保证它必须配 aa=fsr，请求了就必须看到）；
    #   反向认两条来路（`--set fsr.temporal=true` 也是合法开法）。反向若只看具名旗标，
    #   `--set aa=fsr --set fsr.temporal=true` 会被判成"门关不拢"——而门是开着的。
    tempEff = bool(req_key(fsrSec, "temporalEffective", "fsr 段", say=say))
    tempCfg = req_key(fsrSec, "temporalConfig", "fsr 段", say=say)
    fsrTempRequested = (cfg.fsr_temporal
                        or set_switch_on(cfg.overrides, "runtime", "fsr.temporal"))
    if cfg.fsr_temporal and not tempEff:
        fail(f"请求 --fsr-temporal 但 vendor 时域没开（配置键 fsr.temporal = {tempCfg}，"
             f"FSR 接进图 = {fsrOn}，TAA 在图 = {taaOut is not None}）"
             " ⟹ 这条读数会是「纯空间升频」却被记成时域档", say=say)
    if not fsrTempRequested and tempEff:
        fail("默认档（fsr_temporal 关）却开着 vendor 时域 ⟹ 门关不拢，"
             "「FSR 关 = 逐位不变」的红线含义已失效。⚠ 若这一档是用 `--set aa=fsr` 进来的：\n"
             "     fsr 块出厂值是 temporal=true / jitter=true（= vendor 设计点），而工具的每个臂\n"
             "     必须是**自己写出来的那个配置**（不写键 = 静默换臂）——显式补\n"
             "     `--set fsr.temporal=false --set fsr.jitter=false` 才是 --aa fsr 的纯空间臂", say=say)
    # fsr_jitter 生效核对（正向 = 必须看到「已接入」并读出相位数；反向 = 门关不许接入）。
    # 旧数据源 = `fsr_jitter: 抖动已接入投影…相位 N` 行（只在接了时打）；新 = fsr 段的
    # jitterWired / jitterPhase（wireFsrJitter 的裁决结果 = usable ∧ 配置 fsr.jitter）。
    # 反向的口径与 fsr_temporal 同：`--set fsr.jitter=true` 也是一条合法开法。
    jitWired = bool(req_key(fsrSec, "jitterWired", "fsr 段", say=say))
    jitPhase = req_key(fsrSec, "jitterPhase", "fsr 段", say=say)
    if cfg.fsr_jitter and not jitWired:
        fail(f"请求 --fsr-jitter 但抖动没接进投影（fsr.jitterWired = false，FSR 接进图 = {fsrOn}）"
             " ⟹ 抖动静默没接（键名漂了 / 生效判据被改）", say=say)
    if not (cfg.fsr_jitter or set_switch_on(cfg.overrides, "runtime", "fsr.jitter")) and jitWired:
        fail(f"默认档（fsr_jitter 关）却把抖动接进了投影（相位 {jitPhase}） ⟹ 门关不拢"
             "（`--set aa=fsr` 进来的话要显式 `--set fsr.jitter=false`，理由见上面 temporal 那条）", say=say)
    if fsrOn or jitWired:
        bits = []
        if fsrOn:
            bits.append("时域=vendor累积历史" if tempEff else "时域=纯空间")
        if jitWired:
            bits.append(f"抖动相位 {jitPhase}")
        say(f"FSR档: {' · '.join(bits)} ✓")
    if vel is not None and att_built(vel, say=say):
        # 速度场必须与深度**同网格**：它的输出单位是"渲染分辨率像素"，网格不同则单位错。
        velDims = att_size(vel, say=say)
        if velDims != render_grid:
            fail(f"velocity RT {velDims[0]}x{velDims[1]} ≠ 渲染网格 "
                 f"{render_grid[0]}x{render_grid[1]}——速度场必须与深度同网格", say=say)
        say(f"速度场: velocity {velDims[0]}x{velDims[1]} = 渲染网格 ✓")
    if size and dims and gbuf is None and dims != size:
        fail(f"请求 --size {size[0]}x{size[1]} 实得 {dims[0]}x{dims[1]}"
             f"（headless 下 headless_size 应当直接生效；回包后缓冲实测："
             f"{backbuffer[0]}x{backbuffer[1]}）", say=say)
    say(f"网格   : 后缓冲 {backbuffer[0]}x{backbuffer[1]}  渲染 {render_grid[0]}x{render_grid[1]}"
        f"  render_scale={scaleEff}"
        if dims else "网格   : 未取到（PNG 头异常？）")
    return errors, warnings


# ── 出图后的像素自检：钳位 + 曝光带（债-141 工作包 2 · 2026-10-27）────────────────
# **要防的东西**：2026-10-21 的 env faces 回落 SH 漏归一（×6.5e4）+ sRGB 当线性让出厂画面
# **整帧钳到白**，而 `smoke` / `test` / `regress` 全绿了 8 天（`docs/还债总账.md` 债-141、
# `git:docs/债140_跨驱动与上游取证.md` §8.1 的「先问这张图有没有分辨力」）。本工具当时的失效
# 形态最诚实也最坏：它只数 `[error]` 级日志行，而**过曝不产生 error**。
#
# 两条判据是**互补**的，不是冗余：
#   · 钳位（阈值与算子在 `tools/regress.py` §2b，单一来源）守「整帧截断」——粗、绑配置松。
#     **白侧对一切档 FAIL**（一张钳到白的图在任何档上都不该被当判据的底）；黑侧只在交付帧档
#     FAIL、其余档出声不判（合成靶与 gbuf 直读图的大片纯黑是设计态 → `clamp_state`）。
#   · 曝光带守「还没截断但已经偏亮/偏暗」——细、绑配置，所以只在出厂交付档自动判。
#     灵敏度实测：`--set scene:exposure=2.0`（线性 ×2 ≈ 原缺陷「2–4 倍过亮」的下界）
#     纯白占比仍是 **0.000%** ⟹ 钳位判据**抓不到** ×2，只有带抓得到（p50 94.9 > 75）。
#     反过来钳到白的档（实测 `--set scene:exposure=1000` ⟹ 纯白 **91.592%**）在带**只报不
#     判**的那一档照样被钳位拦下——白占比 ≥10% 时 p95 必为 255（合成图实测），所以两条在
#     判定档下会同红，先红的是钳位（归因更准），而只有钳位红的时候是带被覆盖降级的时候。

# 🔴 **带的出处**：机器 8060S / RADV STRIX_HALO；配置 = 仓库 `configs/` 出厂交付档
# （aa=off、`scene:exposure=1.0`、`scene:environment.intensity=1.0`、HDR 素材不在场 ⟹ 走
# **faces 回落路**，也就是债-141 的案发档）；出图 = `just shot`（1280×720，第 8 帧），
# 像素 sha256 `bbc951f3…`。口径 = `regress.luma_percentiles`（Rec.709，sRGB 字节域，最近秩）。
#
#     交付帧【本包 2026-10-27 重测】 p1 4.1 / p50 **55.7** / p95 **231.1** / p99 233.9；
#                                     纯白 0.000% / 纯黑 0.088%
#     灵敏度臂【本包同日重测】        `--set scene:exposure=2.0` ⟹ p50 **94.9** /
#                                     p95 244.2（纯白仍 0.000%）
#     钳位对照臂【本包同日重测】      `--set scene:exposure=1000` ⟹ 纯白 **91.592%**
#                                     `--set scene:environment.intensity=1000` ⟹ 纯白 **32.364%**
#     原缺陷形态【债-141 台账记录，本包未复现】6.5e4 倍 ⟹ 整帧钳到白（纯白 ~100%）
#
# 带区间取「交付读数居中、灵敏度臂在带外」的粗档：p50 上下各留 ~1.4× / 0.72× 的余量，
# p95 留 231.1 → [180, 250]。**故意不贴着读数写**——贴着写的带会在任何无关改动上误红，
# 而误红一次就有人来加豁免（零容差红线最怕豁免清单）。
#
# 🔴 **重立带规程**（同截图锚的先例：改光照链后重测登记，**不许当场放宽**）：
#   1. 只有当**光照/曝光链本身**被有意改动（tonemap / ACES / env 归一 / 出厂 exposure /
#      交付机位）才允许重立；「这条带老红」不是理由——先归因，红得没道理就去修图。
#   2. 重立 = 同一台机、同一份出厂配置重跑两臂：`just shot` 与
#      `just shot --set 'scene:exposure=2.0' --band`，把新读数连同**日期 / 机器 / 像素
#      sha256** 写进上面那个出处块，再改 BAND_* 常数（改常数不改注释 = 下次没人知道带是
#      哪来的，也就没人知道它还能不能信）。
#   3. **灵敏度臂必须仍在带外**。落回带内 = 这条带已经失去分辨力，重立无效（要换判据）。
BAND_P50 = (40.0, 75.0)     # 出厂交付帧实测 55.7；×2 臂 94.9 必须在带外
BAND_P95 = (180.0, 250.0)   # 出厂交付帧实测 231.1；×2 臂 244.2 在带内（p50 半边负责抓它）


def band_verdict(p50: float, p95: float) -> tuple[bool, str]:
    """曝光带判定本体（吃两个统计量，不吃图/磁盘/时钟）。返回 (是否越界, 越界描述)。"""
    bad = []
    if not (BAND_P50[0] <= p50 <= BAND_P50[1]):
        bad.append(f"p50 {p50:.1f} ∉ [{BAND_P50[0]:.0f}, {BAND_P50[1]:.0f}]")
    if not (BAND_P95[0] <= p95 <= BAND_P95[1]):
        bad.append(f"p95 {p95:.1f} ∉ [{BAND_P95[0]:.0f}, {BAND_P95[1]:.0f}]")
    return (bool(bad), "；".join(bad))


def band_mode(*, overrides: list[str] | None = None, from_build: bool = False,
              config_base=None, aa: str | None = None, ssr: bool = False,
              render_scale: float | None = None, clip: int | None = None,
              fsr_temporal: bool = False, fsr_jitter: bool = False,
              gbuf: int | None = None, force: bool = False) -> tuple[bool, str]:
    """这次跑**该不该**按曝光带判定（纯函数，selftest 直接驱动）。返回 (判定?, 说明)。

    带是按「出厂交付档那一帧」标的，所以任何**换配置基准**的来路都让它不再适用（只报不判）：
    `--set`（含 `--set aa=…` 这类等价开法）、`--from-build`（跑 build 副本调试现场）、
    `--config-base`（qa 靶配置：阴影/湿面全关，本来就不是交付帧）、会改渲染路径的具名
    旗标 `--aa/--ssr/--render-scale/--clip/--fsr-*`，以及 `--gbuf N`——**G-buffer 通道直读拍
    的根本不是交付帧**（metalrough / position 通道的天空就是纯黑，实测 0/3 通道 65.7%、
    2/4 通道 99.9%+），拿交付档标定的带去判它 = 在合法档上误杀。
    🔴 **`--size` 故意不在列**：分位数是对**同一场景同一机位**的像素分布求的，换分辨率只是
    换样本数——实测（2026-10-27，本机同一次构建两档）1280×720 与 1600×900 的 p50/p95 读数
    **逐字相同**（55.7 / 231.1），纯黑 0.088% vs 0.087%。把它当"覆盖"会让每次 `--size`
    都自动降级成只报不判——那正是这条判据最容易被静默绕过去的方式。
    🔴 无论这里判不判，**白侧钳位照旧 FAIL**（与本函数返回什么无关）：只报不判降级的是
    「亮了多少」这条细判据与**黑侧**钳位，不降级「整帧钳到白」这条粗判据（黑侧的射程实测
    → `regress.clamp_state`）。反过来 `--band` 把黑侧也升回判定——这正是它存在的意义。
    """
    dev = []
    if overrides:
        dev.append(f"set[{', '.join(overrides)}]")
    if from_build:
        dev.append("from-build")
    if config_base is not None:
        dev.append(f"config-base={config_base}")
    if aa:
        dev.append(f"aa={aa}")
    if ssr:
        dev.append("ssr")
    if render_scale is not None:
        dev.append(f"render_scale={render_scale}")
    if clip is not None:
        dev.append(f"clip={clip}")
    if fsr_temporal:
        dev.append("fsr-temporal")
    if fsr_jitter:
        dev.append("fsr-jitter")
    # 🔴 `is not None` 而不是真值判断：0 号通道（albedo）大片纯黑同样是设计态（实测 65.7%），
    #    `if gbuf:` 会把它读成"没开"，于是 `--gbuf 0` 每次红在钳位上（同旧 gbuf_channel 的 `n > 0` 坑）。
    if gbuf is not None:
        dev.append(f"gbuf={gbuf}")
    if force:
        return True, "强制判定（--band）" + (f"，带覆盖 {dev} 已被旗标压过" if dev else "")
    if dev:
        return False, f"带覆盖 {dev} ⟹ 只报不判（带按出厂交付档标定）"
    return True, "默认交付档 ⟹ 自动判定"


def image_verdict(png, *, judge_band: bool, judge_black: bool | None = None,
                  band_note: str = "", say=print) -> None:
    """出图后的像素自检：① 钳位（白侧一切档 FAIL，黑侧见 `regress.clamp_state`）
    ② 曝光带（`judge_band` 才判）。

    `judge_black` 默认跟 `judge_band`；FSR 档显式传 True：`--aa fsr` 的黑图不是诊断设计态，
    而是接线 bug（2026-12-09 实测 = `ao_apply` 条目绑了没人写的 `ssr_applied`；修复前后
    都是 `errors=0`，只有像素能看见）。其余非交付档仍按 `regress.clamp_state` 的误杀清单
    只出声不判。

    与 `verdicts` 同一条可测性纪律：输入是**已解码的像素**，函数体不碰磁盘/时钟/网络——
    解码由 main 做（它本来就要看图在不在盘上），selftest 因此能拿合成 Png 逐条驱动它。

    🔴 顺序是判据的一部分：**先钳位、后带**，为的是**归因**而不是覆盖度。实测关系（2026-10-27
    工作包 2，合成图验证）：白占比 ≥ 10% ⟹ 那些像素就是全图最大值 ⟹ **p95 必为 255**
    ⟹ 带在判定档下**必然同红**。所以先判钳位不会"漏掉"带，只会把话说明白：带出界只说
    "偏亮/偏暗"，钳位说的是"这张图已经不能当位比的底，先修曝光"。钳位真正**独立**于带的
    地方在射程：带只在交付档判（`--set scene:exposure=1000` 那档带只报不判，实测靠钳位
    FAIL），而 regress 的 ab/floor/burst 根本没有带。
    """
    # 延迟 import：`regress` 在**模块级** `import smoke`（采集层复用），smoke 反向若也写在
    # 模块级就是循环 import——regress 执行到 `import smoke` 那行时自己还没定义任何名字，
    # `from regress import clamp_stats` 会拿到半份模块。判据本体（阈值/算子）都在 regress，
    # 这里只做接线与判定，不复制第二个实现。
    import regress

    white, black = regress.clamp_stats(png)
    p50, p95 = regress.luma_percentiles(png)
    say(f"画面   : 纯白 {white * 100:.3f}% 纯黑 {black * 100:.3f}%  "
        f"Rec.709 p50={p50:.1f} p95={p95:.1f}（字节域）  曝光带：{band_note}")
    # 黑侧与带同判据（只在交付帧档才有资格 FAIL，理由逐条写在 regress.clamp_state 的实测块
    # 里：gbuf 直读图与合成靶的大片纯黑是**设计态**，一律判红会误杀 `just ssr-target` /
    # `just analytic` 这类既有档）；白侧不受管辖——实测 13 条既有档无一误报，而债-141 的
    # 案发形态就是钳白。
    state, note = regress.clamp_state(white, black,
                                      judge_black=judge_band if judge_black is None else judge_black)
    if state == regress.CLAMP_CLAMPED:
        fail(f"画面零分辨力（钳位）：{note} —— 这张图上位比/统计/曝光带判据一律作废"
             "（债-141：出厂全白 8 天而 smoke/test/regress 全绿，栽的就是「白屏帧上比 sha1」）。"
             "先修曝光链再谈对比", say=say)
    if state == regress.CLAMP_WARN:
        say(f"画面   : {note}")
    if not judge_band:
        return
    bad, note = band_verdict(p50, p95)
    if bad:
        fail(f"曝光带出界：{note} —— 出厂交付档实测 p50 55.7 / p95 231.1（2026-10-27，"
             "8060S/RADV STRIX_HALO，faces 回落路）。先归因（env 归一 / exposure / tonemap /"
             " 交付机位），改动了光照链才按 BAND_* 常数处的**重立带规程**重测登记，"
             "**不许当场放宽区间**", say=say)


# ─────────────────────────────────────────────────────────────────────────────


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(
        description="Knodax 一次性 headless 冒烟 / 截图（走 KDX_CONFIG_DIR，不碰配置副本）")
    ap.add_argument("mode", choices=("smoke", "shot"))
    ap.add_argument("--frames", type=int, default=8,
                    help="第 N 帧截图（默认 8 = 出厂交付帧口径）。轮 `GET /state` 到 "
                         "`frame >= N` 再 `POST /shot` 收单。🔴 落点是「看到 frame ≥ N 之后的"
                         "**下一次收单**」，不是精确第 N 帧：静态档逐位等价（第 8 帧 = 第 60 帧"
                         "同哈希，实测），带时域历史或帧驱动运动的档要精确帧号请走 "
                         "`POST /shotburst {\"start_frame\": N}`（tools/regress.py 的口径）")
    ap.add_argument("--start-frame", type=int, default=None, metavar="N",
                    help="**精确帧号**采集：走 `POST /shotburst {\"start_frame\": N, \"n\": 1}`，"
                         "首张保证落在第 N 帧（引擎侧债-89 的绝对锚点，锚已过 = 409，不静默退回相对）。"
                         "🔴 给本旗标时 `--frames` 不再参与采集口径。用途：带时域历史的档（实时 RTGI 链 / "
                         "taa / fsr-temporal）在 `--frames` 的轮询口径下**跨进程不可复现**（实测出厂实时档"
                         "连跑 6 次出 4 种哈希），而钉住帧号后逐位可复现（实测 start_frame=64 三次独立进程"
                         "同哈希）⟹ 时域档的逐位锚只能从这里立。与 `--gbuf` 互斥")
    ap.add_argument("--size", default="",
                    help="截图尺寸 WxH（= patch runtime.lua 的 headless_size，创建期量；"
                         "不给 = 用配置基准里的值）")
    ap.add_argument("--name", default="smoke_shot", help="shot 的 PNG 名（screenshots/<name>.png）")
    ap.add_argument("--gbuf", type=int, default=None, metavar="N",
                    help="G-buffer 通道直读（N = 通道号，0 = albedo）：作为 `POST /shot "
                         "{\"gbuf\": N}` 的字段发出去，**不进配置**。该档下引擎忽略 --name、"
                         "出图名写死 screenshots/gbuffer_N.png ⟹ 本工具按那个名字核对，且尺寸"
                         "判据的基准换成渲染网格（不是后缓冲）。🔴 N = 0 也算开（旧实现拿 "
                         "`n > 0` 判开关，ch0 每次误报「没拿到截图」）。上界不在这里挡："
                         "合法通道数由引擎定，工具重复实现一遍 = 两处规则漂移的机会")
    ap.add_argument("--render-scale", type=float, default=None,
                    help="runtime.lua render_scale（内部渲染分辨率倍率，批 14.3；"
                         "不给 = 用配置基准里的值）。会**核对引擎实际生效值**，"
                         "传了没生效即 FAIL，不会静默跑在默认档上")
    ap.add_argument("--ssr", action="store_true",
                    help="runtime.lua ssr 块 enabled = true（屏幕空间反射，批 15.3B 起 = "
                         "trace + apply 两 pass）。双向核对读 /state 能力段：开了没建齐 ssr_trace/"
                         "ssr_applied 两附件 = FAIL；没开却出现了 = FAIL（门关不拢 = 「门开=门关"
                         "逐位相同」红线失效）。"
                         "🔴 债-129 S3-C 起没有「图形态不支持」这一档：缺 G-buffer 通道齐备的"
                         "自定义图配 ssr.enabled=true 是**引擎拒启动**（smoke 报「引擎非零退出」）")
    ap.add_argument("--aa", choices=("off", "fsr", "taa"), default=None,
                    help="runtime.lua aa（批 14.6 抗锯齿三态开关）：off = 出厂默认（无 TAA "
                         "无 FSR，红线 A 那张图）；fsr = FSR3-upscaler 做抗锯齿（隐含打开"
                         "逐像素速度场——velocity 由 aa 派生，债-129 S2.5-C 起不再是独立键，"
                         "调参走 --fsr-temporal/--fsr-jitter）；taa = 自研 TAA "
                         "做抗锯齿（原 --taa，调参 --clip）。互斥是**结构性的**——旧「--taa 撞 "
                         "--fsr-temporal」那类组合根本表达不出来。不给 = 用配置基准里的值。"
                         "双向核对：请求了没建对应 pass = FAIL；没请求却建了 = FAIL（门关不拢）")
    ap.add_argument("--fsr-temporal", action="store_true",
                    help="runtime.lua fsr 块 temporal = true（让 vendor 累积历史）。不给 = "
                         "显式写 false = 纯空间 EASU+RCAS，每帧 reset、**按构造无鬼影**。必须配 "
                         "--aa fsr（其余态下该调参没有消费者 = 空开关）。生效核对读 /state fsr 段"
                         "的 temporalEffective——读**生效**而不是**请求**")
    ap.add_argument("--fsr-jitter", action="store_true",
                    help="runtime.lua fsr 块 jitter = true（FSR 自己的 Halton 抖动，相位 = "
                         "8·(上屏宽/渲染宽)²，0.75 档实测 14）。必须配 --fsr-temporal：单独开它"
                         "只会让输入图整体亚像素平移而没有任何东西去抵消。⚠ 它与 taa.jitter_scale "
                         "是**两个独立旋钮**，不是同一个的别名")
    ap.add_argument("--from-build", action="store_true",
                    help="以 build/kdx/configs 副本为基准（跑调试现场；默认用仓库 configs/）。"
                         "⚠ 它**不**豁免陈旧产物检查——换的是配置基准，不是产物新鲜度；"
                         "要跑旧 SPV/旧二进制请显式 --allow-stale")
    ap.add_argument("--allow-stale", action="store_true",
                    help="把「陈旧产物」（SPV 旧于源 / 二进制旧于 .cppm 源）从**拦下不出图**"
                         "降级回一行提示。默认是拦：2026-10-19 实测，只打'注意'照常报 PASS 会让"
                         "'改动没编进去'被读成'改动没效果'。本旗标给'故意跑现有产物复现问题'用，"
                         "代价是本次的图不能当作「改动生效」的证据（日志里会写明豁免了几条）")
    ap.add_argument("--set", dest="overrides", action="append", default=None,
                    metavar="[FILE:]KEY=VALUE",
                    help="通用配置注入（可重复）：对 staging 的配置文件走 patch_lua "
                         "（键命中 ≠ 1 即 FAIL，护栏与具名旗标同源）。例：`just shot --name "
                         "wetoff --set strength=0` = 湿面关消融档。作用在具名旗标**之后** = "
                         "显式注入覆盖具名档。带 `FILE:` 前缀换目标文件，FILE = 仓库 configs/ "
                         "里实际存在的 .lua（从磁盘派生，本 help 不抄名单；缺省 runtime；键名以 "
                         "configs/<文件>.lua 本体为准）。⚠ **字符串值必须自己带引号**："
                         "`--set shadow:mode=pcss` 写进 lua 是 `mode = pcss` = nil = 回落默认，"
                         "patch_lua 现在直接拒收这种裸值。例：`--set camera:mode='\"trackball\"'` "
                         "换机位模式。⚠ 采集参数**不在这里**：G-buffer 直读是具名旗标 `--gbuf N`"
                         "（→ `POST /shot {\"gbuf\": N}`），写进 lua 就是「配置里写了、没人读」的空开关")
    ap.add_argument("--config-base", type=Path, default=None,
                    help="以任意配置目录为基准（如 qa/configs/ssr_rig、qa/configs/analytic）。"
                         "与 --from-build 互斥。走的是同一套 staging + 生效核对，"
                         "**不碰该目录也不碰 configs/ 副本**——靶配置因此可以直接放仓库里跑")
    ap.add_argument("--clip", type=int, default=None,
                    help="scene.lua taa.clip_mode = N（历史裁剪档位：0 门关硬盒 / 11 上一版"
                         "交付档 / 13 现行交付档）。🔴 必须配 --aa taa：TAA 不在图时该键根本不被"
                         "消费，单独给它会静默量到一张「什么都没改」的图。档位是否**真的生效**靠"
                         "阳性对照：`clip_mode = 0` 的哈希必须与 11/13 不同（实测 `37b6a5f2…` ≠ "
                         "`360ce0d2…`）。⚠ **别拿「11 与 13 必须不同」当对照**——静止机位下两者"
                         "逐位相同（`360ce0d2…` = 红线 B），臂 13 只在 `motion > 0` 时才分家，"
                         "这正是它转正零像素代价的原因；拿它当对照会把一个正确行为报成回归")
    ap.add_argument("--band", action="store_true",
                    help="强制按**曝光带**判定出图（p50/p95 落区间，见 BAND_* 常数的出处块），"
                         "并把**黑侧**钳位一起升回判定。默认只在出厂交付档自动判（无 --set/"
                         "--from-build/--config-base/渲染旗标），带覆盖时只报不判——本旗标把"
                         "「只报」升回「判」，灵敏度对照臂（`--set 'scene:exposure=2.0'`）靠它"
                         "才有判据。🔴 **白侧钳位不受本旗标管辖**：整帧钳到白在任何档都 FAIL")
    ap.add_argument("--timeout", type=int, default=90,
                    help="引擎最长存活秒数（默认 90）：覆盖「等 RPC 起来 → 跑到第 N 帧 → "
                         "/shot → /quit」整段。/quit 之后另有 30s 收尾宽限（smoke.QUIT_GRACE_S）")
    ap.add_argument("--sync", "--syncval", dest="sync", action="store_true",
                    help="在 VK_LAYER_VALIDATE_SYNC=1 下跑 = 打开 VVL 的同步验证（syncval），"
                         "hazard 以 [error] 落日志 ⟹ 计入 errors。默认不开（syncval 有实打实的"
                         "CPU 成本，且它查的是「依赖漏没漏」而不是「画面对不对」，逐位红线档不需要它）。"
                         "⚠ 本机 VVL 自述 validate_sync 默认 false，而 SDK 文档里 "
                         "VK_LAYER_ENABLES=VK_ENABLE_SYNCHRONIZATION_VALIDATION 那几个写法是 "
                         "no-op——唯一有效开关就是这个 env（详见本文件 docstring）")
    # 量具自检入口（与 `just regress selftest` 同源；无引擎、毫秒级）。走旁路而不是
    # argparse 正门：mode 是必填位置参数，而 `--selftest` 是元命令、不是运行档。
    if "--selftest" in sys.argv:
        return argparse.Namespace(mode=None, selftest=True)
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    if getattr(args, "selftest", False):
        # 元命令：跑自检就退出，不碰引擎、不碰 staging（用例全是合成数据，毫秒级）。
        selftest()
        return 0
    size = parse_size(args.size)
    if "/" in args.name or ".." in args.name:
        fail(f"--name 只准文件名（不要带路径），收到 {args.name!r}")

    exe = check_prereq()
    single_instance_or_die()

    print(f"主机   : {socket.gethostname()} · {platform.system()} {platform.release()} · {git_state()}")
    # 同步验证档的现场记录：syncval 是本工具唯一"改 env 才成立"的臂，而 env 不在上面那行
    # 配置摘要里——不写出来，事后拿着 errors=0 的读数无法回答"这次到底开没开"。
    print(f"同步验证: {'开（VK_LAYER_VALIDATE_SYNC=1，hazard 计入 errors）' if args.sync else '关（默认）'}")
    # 陈旧产物检查（默认拦下；理由与豁免语义 → guard_freshness 的注释）
    guard_freshness(stale_shaders(), stale_binary(), allow_stale=args.allow_stale)
    if diff := dirty_build_copy():
        print(f"[smoke] 注意（build 副本 configs/ 与仓库不同）: {', '.join(diff)}")

    # RPC 门由 stage_configs 在 staging 里打开，端口每次现挑（不赌 8788 空着）。它现在同时是
    # **采集通路**（`/shot` 出图 + `/quit` 退出）与**能力判据的数据源**（`/state`）——
    # 两个角色共用一条通道，所以"RPC 没起来"从"少一份快照"升级成"本次什么都采不到"。
    rpcPort = pick_rpc_port()
    shot_file = (f"{STAGING.name}/probe.png" if args.mode == "smoke"
                 else f"screenshots/{args.name}.png")
    # gbuf 直读档：引擎忽略请求里的 file、出图名写死 screenshots/gbuffer_N.png
    # ⟹ "请求的名字"与"该出现在磁盘上的名字"从这里分叉（判 PASS 与末尾的丢弃都按后者）。
    # 🔴 `is not None` 而不是真值判断：0 号通道（albedo）是合法档，`if args.gbuf:` 会把它读成"没开"。
    gbuf = args.gbuf
    if gbuf is not None and gbuf < 0:
        fail(f"--gbuf 要 0..N 的通道号（0 = albedo），收到 {gbuf}；不出 gbuf 图就别给这枚旗标")
    # `--start-frame` 走的是 /shotburst 的 n=1 通路，出图名由本函数从回包取；`--gbuf` 的出图名
    # 由引擎写死（writeCapturePng）。两条命名口径叠在一起没有实测过的落点，不在这里猜。
    if args.start_frame is not None and gbuf is not None:
        fail("--start-frame 与 --gbuf 互斥：精确帧采集走 /shotburst 的 n=1 通路，"
             "gbuf 直读的出图名另有口径（screenshots/gbuffer_N.png），叠起来没有可核对的落点名")
    if args.start_frame is not None and args.start_frame < 1:
        fail(f"--start-frame 要 ≥ 1 的绝对帧号（引擎侧同口径：锚 = [1, 2^32)），收到 {args.start_frame}")
    expect_file = f"screenshots/gbuffer_{gbuf}.png" if gbuf is not None else shot_file
    stage_configs(args.from_build, size,
                  args.render_scale, args.aa,
                  args.clip, args.fsr_temporal, args.fsr_jitter,
                  ssr=args.ssr, config_base=args.config_base,
                  overrides=args.overrides, rpc_port=rpcPort)
    # ── 生效事实的唯一来源 = staging 之后的配置（config-base + 具名旗标 + --set 已按序合并）──
    # 期望判据与旗标守卫都读它，不再从 argv 重推：重推会漏掉 config-base 自带的值（对齐档
    # runtime.lua 就有 `ssr.enabled = true` 与 `aa = "taa"`），把正确行为报成「门关不拢」。
    # 合并顺序只有 stage_configs 一处实现，这里只读结果（读回与 patch_lua 共用定位器）。
    staged = STAGING / "runtime.lua"
    aaEff = lua_string(staged, "aa") or "off"
    ssrEff = lua_switch(staged, "ssr.enabled")
    guard_flags(args.clip, args.aa, args.fsr_temporal, args.fsr_jitter, aa_eff=aaEff)
    base_desc = (str(args.config_base) if args.config_base is not None
                 else ('build 副本' if args.from_build else '仓库 configs/'))
    print(f"配置   : 基准={base_desc}"
          + (f"  start_frame={args.start_frame}（精确帧，--frames 不参与采集）"
             if args.start_frame is not None else f"  frames={args.frames}")
           + f"  size={f'{size[0]}x{size[1]}' if size else '(随配置)'}"
          f"  render_scale={args.render_scale if args.render_scale is not None else '(随配置)'}"
          f"  ssr={'on' if ssrEff else 'off'}  aa={aaEff}"
          + (f"  fsr(temporal={'on' if args.fsr_temporal else 'off'}"
             f",jitter={'on' if args.fsr_jitter else 'off'})" if args.aa == "fsr" else "")
          + (f"  set[{', '.join(args.overrides)}]" if args.overrides else "")
          + f"  rpc=127.0.0.1:{rpcPort}（出图 + 能力判据数据源）")
    if gbuf is not None:
        print(f'出图   : --gbuf {gbuf} ⟹ 走 `POST /shot {{"gbuf": {gbuf}}}`，'
              f"引擎忽略 --name，按 {expect_file} 核对")

    # 引擎输出直接落 LOG_PATH（run_engine 里打开），main 不再二次转写；`/state` 能力快照在
    # `/shot` 之后、`/quit` 之前取（读到的才是被截那一帧附近的图）。
    code, log, secs, state, shot_reply = run_engine(
        exe, args.timeout, args.sync, rpcPort, args.frames, shot_file, gbuf,
        args.start_frame)
    shot_path = BUILD_KDX / expect_file
    # 判据段整体住进 verdicts()（债-130①），它自己不碰磁盘 ⟹ 图在不在、PNG 多大由这里读好传进
    # 去。🔴 **顺序是隐式契约，别把这两行挪进 verdicts 之后再算**：
    #   · 为什么必须先读：verdicts 里「没拿到截图」那条判据要在缺图时干净红掉，而 `png_size`
    #     对不存在的文件会抛 FileNotFoundError。`is_file()` 先判 = 缺图走判据、不走异常。
    #   · 残余差异窗口（重构前 png_size 在 code!=0 判据**之后**才跑）：只剩「引擎非零退出 且
    #     截图文件存在但 open() 抛 OSError（权限/IO 错）」这一种组合——原来是干净 FAIL，现在会
    #     抛 traceback。它不出现在任何正常路径上（文件在且可读才可能进 open），不值得为它把
    #     判据函数重新绑上磁盘；真要收，就把这两行做成 verdicts 的惰性入参（Callable）。
    exists = shot_path.is_file()
    errors, warnings = verdicts(code, log, VerdictCfg(
        expect_file=expect_file, shot_exists=exists, shot_reply=shot_reply,
        dims=png_size(shot_path) if exists else None, size=size,
        render_scale=args.render_scale,
        ssr=ssrEff, fsr_temporal=args.fsr_temporal, fsr_jitter=args.fsr_jitter,
        clip=args.clip, sync=args.sync, aa_eff=aaEff, overrides=args.overrides,
        gbuf=gbuf, state=state))
    # ── 出图后的像素自检（债-141 工作包 2）：钳位（一切档）+ 曝光带（出厂交付档）──────
    # 位置在 `verdicts` **之后**：引擎崩 / 没出图 / 尺寸对不上，那些归因比"这张图是白的"
    # 更有信息量，要先出声（verdicts 首条失败即退出，天然在前面）。
    # 位置在结果汇总**之前**：钳位帧不该以 `结果 : PASS` 的形态离开终端——那正是本债的案发
    # 形态（全白 8 天而三条命令全绿）。fail() 直接 exit(1)，退出码就是判据。
    if exists:
        judge, band_note = band_mode(
            overrides=args.overrides, from_build=args.from_build,
            config_base=args.config_base, aa=args.aa, ssr=args.ssr,
            render_scale=args.render_scale, clip=args.clip,
            fsr_temporal=args.fsr_temporal, fsr_jitter=args.fsr_jitter,
            gbuf=gbuf, force=args.band)
        import regress  # 延迟 import 的理由 → image_verdict 的注释
        try:
            img = regress.png_decode_file(shot_path)
        except (regress.PngError, OSError) as exc:
            fail(f"截图解不开（{type(exc).__name__}: {exc}）——钳位/曝光带判据无法求值，"
                 "这张图不能当画面判据（先 `python3 tools/regress.py selftest` 分读图器还是文件）")
        # FSR 档黑侧强制判定：见 image_verdict 的 judge_black 注释。gbuf 直读绕过 FSR，
        # 不把那条诊断图的合法黑算进来。
        image_verdict(img, judge_band=judge, band_note=band_note,
                      judge_black=judge or (aaEff == "fsr" and gbuf is None))
    kb = shot_path.stat().st_size // 1024
    if args.mode == "smoke" and gbuf is None:
        print(f"截图   : {kb} KB（冒烟探针，随 staging 丢弃）")
        shot_path.unlink(missing_ok=True)
    elif args.mode == "smoke":
        # gbuf 直读档的产物**不在 staging 里**（引擎写死 screenshots/gbuffer_N.png），
        # 照探针那句"随 staging 丢弃"去删，删掉的正是用户这次跑要的那张图。
        print(f"截图   : {shot_path} ({kb} KB) — gbuf 直读产物，不随 staging 丢弃")
    else:
        print(f"截图   : {shot_path} ({kb} KB)")
    print(f"日志   : {LOG_PATH.relative_to(ROOT)}")
    print(f"结果   : {'FAIL' if errors else 'PASS'}  errors={len(errors)}"
          f"  warnings={len(warnings)}  用时 {secs:.1f}s")
    return 1 if errors else 0


def selftest(quiet: bool = False) -> list[str]:
    """量具自检（无引擎、毫秒级；由 `regress selftest` 调用）。三块，各钉一类静默失效：

    **① `patch_lua` 文本补丁器**——单行子表那个 bug 的失效形态是**静默改坏配置**：护栏全绿、
    smoke 报 PASS errors=0，而量的是默认档（`--set shadow:izb.on=true` 曾把同块的 `grid`/
    `dump_frame` 一起吃掉）。断言全部打在**真配置的临时副本**上 ⟹ 配置格式变了（比如 izb 块
    改成多行）也会在这里红，而不是在某次判据里静默失效。

    **② 判据段 `verdicts`（债-130① + 能力观测批 2）**——"看起来在工作其实没有"这类错靠下一次
    人肉跑发现不了，而判据唯一的资产就是「它还能不能看见东西」。每条判据要**两个方向**都有用例：
    判据被改坏（失效）要红，判据被**放宽**也要红。旧判据吃日志文案，"放宽"靠"近似但不等于"的
    近邻行抓（2026-10-16 实测：42 条"改成不可能匹配"的变异全被抓，21 条"放宽"的变异首轮只抓到
    5 条）；批 2 起能力判据吃 `/state` 回包，夹具换成合成 JSON，"放宽"的对应形态变成**来源坏**：
    段整个没了 / 字段改名 / 条目缺键 / 名字前缀相似——这些必须红（⑭ 组），而它们恰是旧夹具形态
    （手抄日志行）写不出来的。日志侧近邻行用例仍保留给运行模式类判据。

    **③ 陈旧产物检查 `guard_freshness`（2026-10-19）**——"跑的是旧 SPV/旧二进制"必须能让运行
    FAIL；三态（拦/放行/豁免降级）与"非空但无害"的反向用例逐条钉住，拦截条件被改成恒不触发
    时这里要红（⑮ 组）。

    **④ 出图像素自检 `image_verdict`（债-141 工作包 2，2026-10-27）**——2026-10-21 出厂画面
    整帧钳到白而 smoke/test/regress 全绿 8 天，病根是判据**看不见像素**。钳位与曝光带各要
    阳性锚点（全白/全黑/×2 灵敏度臂必须红）与反向用例（全 254、出厂交付读数、只报不判档
    不许红）（⑯ 组）。

    🔴 四块都不许加"要引擎"的用例：selftest 被 regress 在**每次判定前**调用，慢一秒 = 每次
    回归慢一秒。
    """
    import tempfile

    done: list[str] = []

    def ok(cond: bool, what: str) -> None:
        done.append(what)
        if not cond:
            raise RuntimeError(f"smoke 自检失败：{what}")

    def patched(src: Path, *pairs: tuple[str, str]) -> str:
        with tempfile.TemporaryDirectory() as d:
            cp = Path(d) / src.name
            cp.write_text(src.read_text(encoding="utf-8"), encoding="utf-8")
            for key, value in pairs:
                patch_lua(cp, key, value)
            return cp.read_text(encoding="utf-8")

    def line(text: str, needle: str) -> str:
        return next((l.strip() for l in text.splitlines() if needle in l), "")

    @contextlib.contextmanager
    def hush():
        """吞掉**负控用例的预期输出**。

        🔴 为什么必须有它：`patch_lua` / `patch_or_append_lua` 的护栏是「命中次数不对就
        `fail()` 出声」——它先往真实 stdout 打一行 `[smoke] FAIL: …` 再抛 SystemExit。
        自检里的负控用例（拼错键、重复键）靠 `except SystemExit` 接住了异常，**但接不住那行
        输出** ⟹ 每次 `regress`（它任何判定前都自动跑一遍 smoke 自检）都会往终端撒两条
        与真失败一模一样的 `[smoke] FAIL:`。
        实测后果：主 agent 用 `grep 命中|不一致` 读锚的判定行，被这两条挤掉，**一次三锚验证
        直接读不出结果**。本仓 AGENTS 反复警告"别拿 grep 判绿"，而这次造陷阱的是工具自己。
        """
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            yield

    def exits(src: Path, key: str, value: str) -> bool:
        try:
            with hush():
                patched(src, (key, value))
            return False
        except SystemExit:
            return True

    shadow = ROOT / "configs/shadow.lua"
    runtime = ROOT / "configs/runtime.lua"
    single = line(shadow.read_text(encoding="utf-8"), "izb = {")
    ok("izb = {" in single and "grid" in single,
       f"configs/shadow.lua 的 izb 仍是单行子表（形态变了请同步改自检）：{single}")

    # ① 阳性锚点（那个 bug 本体）：改单行块的**首键**不许吃掉兄弟键
    one = patched(shadow, ("izb.on", "true"))
    ok("on = true" in one and "grid = 512" in one and "dump_frame = 0" in one,
       f"单行子表改首键后兄弟键必须还在：{line(one, 'izb = {')}")
    ok(one.count("}") >= single.count("}"), "单行子表的右花括号不许被吃掉")

    # ② 单行块的**非首键**要能命中（旧实现直接红在"命中 0 次"）
    two = patched(shadow, ("izb.dump_frame", "7"))
    ok("dump_frame = 7" in two, f"单行子表末键可改：{line(two, 'izb = {')}")
    both = patched(shadow, ("izb.on", "true"), ("izb.grid", "1024"))
    ok("on = true" in both and "grid = 1024" in both,
       f"同块两键连改互不破坏：{line(both, 'izb = {')}")

    # ③ 多行块与顶层键的旧路径逐字不变
    ok("assets = true" in patched(runtime, ("meshlet.assets", "true")), "多行块子键仍可改")
    ok("{ 800, 600 }" in patched(runtime, ("headless_size", "{ 800, 600 }")), "顶层键仍可改")

    # ③′ **两层下钻**（2026-11-17，`rtgi.denoise.*`）：降噪尾那四枚可调常数是本批扫参的
    #    全部旋钮，而它们住在 `rtgi = { denoise = { … } }` 里——本工具此前只能下一层，
    #    结果是**四枚一枚都覆写不到**（"改配置不用重编译"这件事会被工具捡回去）。
    #    四条各钉一个方向：命中对格 / 兄弟键不受害 / 两层块里拼错要响 / 块名拼错要响。
    #    🔴 后两条是**负控**：如果下钻实现成"只在全文里找子键"，前两条照样绿而后两条会红
    #       （全文找 `slow_history` 也能命中一次），所以它们不是装饰。
    four = patched(runtime, ("rtgi.denoise.slow_history", "4"), ("rtgi.denoise.clip_gamma", "1.5"))
    ok("slow_history = 4" in four and "clip_gamma = 1.5" in four,
       f"两层键下钻没改到对格：{line(four, 'slow_history')!r} / {line(four, 'clip_gamma')!r}")
    ok("fast_history = 6.0" in four and "sigma_luma = 1.0" in four,
       f"同块另外两枚被吃掉了（本仓 izb 单行子表那课的翻版）：{line(four, 'fast_history')!r}")
    ok(exits(runtime, "rtgi.denoise.slow_histry", "4"), "两层块里拼错子键必须红")
    ok(exits(runtime, "rtgi.denoise_nope.slow_history", "4"), "两层块名拼错必须红")
    # 短拼写 `denoise.slow_history`（= `--set rtgi:denoise.slow_history=4` 那种写法拆完前缀
    # 之后的形态）**仍然可用**：只下一层时找的是"名为 denoise 的块"，而它在出厂文件里唯一。
    # 这不是放松——它命中 0 次或 ≥2 次照样红（出厂文件里若有人再加一个 `denoise` 块，短拼写
    # 立刻红而不是静默改到另一块，那条运气护栏由 `patch_lua` 自己守）。钉这条是为了
    # **两种拼写都改到同一格**：文档/历史脚本里两种写法都在用，行为不一致比多一层前缀更坏。
    short = patched(runtime, ("denoise.slow_history", "6"))
    ok("slow_history = 6" in short and "fast_history = 6.0" in short,
       f"短拼写与限定拼写改到了不同的格：{line(short, 'slow_history')!r}")

    # ④ 两条护栏不能被上面的改动顺手关掉
    ok(exits(shadow, "mode", "pcss"), "漏引号（原值是字符串而给的是裸值）必须红")
    ok(exits(shadow, "izb.nope", "1"), "拼错键必须红")

    # ④″ 上面两条负控用例**自身**的护栏（本仓 AGENTS「让错的东西编不过 > 让错的东西被看见」）：
    #     护栏必须出声（否则负控是假通过），但那行出声**必须被 hush 收走**（否则 regress 每次
    #     判定前都往终端撒两条与真失败一模一样的 `[smoke] FAIL:`，grep 判绿者读不到判定行——
    #     2026-10-29 实测咬到过）。删掉 hush ⟹ 本条当场红。
    cap = io.StringIO()
    with contextlib.redirect_stdout(cap):
        fired = exits(shadow, "izb.nope", "1")
    ok(fired, "④″ 前置：拼错键这条护栏本身得还在响（不响的负控是假通过）")
    ok(cap.getvalue() == "",
       f"负控用例的 FAIL 行必须被 hush 收走（实得泄漏 {cap.getvalue()[:70]!r}）")

    # ④′ patch_or_append_lua（批 2 靶配置兼容）：在场 = 替换原行；缺席 = 追加在 return 表尾
    #    （Lua 后写赢 ⟹ 表尾才生效）；「在场但命中多次」仍须红——宽容只给整个缺键。
    with tempfile.TemporaryDirectory() as d:
        have = Path(d) / "have.lua"
        have.write_text("return {\n    rpc = false,\n}\n", encoding="utf-8")
        patch_or_append_lua(have, "rpc", "true")
        patch_or_append_lua(have, "rpc_port", "12345")
        txt = have.read_text(encoding="utf-8")
        ok(txt.count("rpc = true") == 1 and txt.count("rpc_port = 12345") == 1
           and txt.index("rpc_port") > txt.index("rpc = true"),
           f"在场键被替换、缺席键追加在**表尾**（后写赢）：{txt!r}")
        broken = Path(d) / "broken.lua"
        broken.write_text("return {\n    rpc = false,\n    rpc = true,\n}\n", encoding="utf-8")
        try:
            with hush():
                patch_or_append_lua(broken, "rpc", "false")
            dup_red = False
        except SystemExit:
            dup_red = True
        ok(dup_red, "键在场但命中 2 次必须红（宽容只给「整个没这个键」，不给「有键读不懂」）")

    # ④‴ lua_config_value（staging 后配置事实的读回）：它与 patch_lua 共用同一个定位器，
    #     所以「写进去的键」必须原样读回来；单行子表 / 多行块两条式子各钉一次。
    #     为什么它必须有自检：main 的 ssr/aa 期望判据全部改吃这里的读回值，读错一格 =
    #     整批判据在错的期望上下结论（门开读成门关 = 正确行为被报成缺陷，或反过来）。
    with tempfile.TemporaryDirectory() as d:
        cf = Path(d) / "runtime.lua"
        cf.write_text('return {\n    aa = "off",\n    ssr = { enabled = false },\n}\n',
                      encoding="utf-8")
        ok(lua_config_value(cf, "aa") == '"off"', "读回：字符串原值（带引号）")
        ok(lua_string(cf, "aa") == "off", "读回：字符串裸值")
        ok(lua_switch(cf, "ssr.enabled") is False, "读回：单行子表的布尔键")
        patch_lua(cf, "ssr.enabled", "true")
        ok(lua_switch(cf, "ssr.enabled") is True, "读回：patch 之后必须读到新值（同一格）")
        # 「config-base true 但 --set false（后写者赢）」的最小现场：文件级证据。
        patch_lua(cf, "ssr.enabled", "false")
        ok(lua_switch(cf, "ssr.enabled") is False, "读回：后写的 false 必须赢")
        ok(lua_config_value(cf, "rtgi.denoise_shape") is None,
           "读回：父块整个缺席 = None（缺键回落默认是合法事实，不是报错）")
        # 多行块形态（仓库 configs/runtime.lua 的 ssr 就是多行）也要能读。
        cf.write_text('return {\n    ssr = {\n        enabled = true,\n    },\n}\n',
                      encoding="utf-8")
        ok(lua_switch(cf, "ssr.enabled") is True, "读回：多行块里的布尔键")

    # ── 判据段（verdicts）的合成现场 —— 债-130① + 能力观测批 2 ────────────────
    # 为什么这一组必须存在：上面那些用例只保证"配置里写了"，判据段才回答"引擎到底有没有
    # 按配置跑"。判据唯一的资产是「它还能不能看见东西」，所以这里的写法是：每条判据造
    # 一份**只坏在它身上**的合成数据，断言"红"且"红在它那一条"（needle）。
    # 批 2 换数据源后夹具是**两种形态**，各喂各的判据：
    #   · 日志骨架 vlog()——运行模式类判据（headless 行、no_vvl、hazard）与设备现场行
    #     （GPU / DGC / 设备规格）仍读日志；
    #   · /state 回包 vstate()——能力类判据（RT / render scale / 后缓冲 / FSR）只读回包；
    #   · /shot 回包 shot_reply（VerdictCfg 字段）——gbuf 直读档的**出图名**判据读它。
    # 🔴 P0 截图通路收敛后 vlog 骨架里**没有**「截图已保存」行：那是引擎自截的产物，
    # 走 `/shot` 后不再发。出图判据改吃磁盘（`shot_exists`），旧行只作为**反向用例**出现
    # （"日志说存了也不许顶替磁盘上没有"）。
    # 🔴 旧夹具形态是"手抄的日志行"，只能表达"这行文案在/不在"，表达不了"来源整个没了"。
    # ⑭ 组前三条正是旧形态天生写不出的（也是本批真正的收获）：
    #   ① 回包里整个 capabilities 段不存在 ⟹ 红（计划 §5 硬规则 2）；
    #   ② 段内字段改名（attachments → rts）⟹ 红（硬规则 1：缺键是错，不许 .get 掉默认值）；
    #   ③ 回包整个没拿到而日志行**全在** ⟹ 红（硬规则 3：绝不回落捞日志——两个来源必有
    #      一个悄悄赢，这条把它钉死）。
    # 骨架那几行日志的形态取自引擎的日志格式串（main_impl.cppm / utils.cppm /
    # vkswapchain.cppm / ecs_frame_diag.cppm），不是凭记忆编的——编出来的形态会验出一条
    # 根本不存在的判据。⚠ 行内的 文件.cppm:NNN 是**格式占位**：判据只吃消息前缀与数字，
    # 不认出处，这些行号**不随源码同步**（本文件里这类夹具行号不追，一次性声明于此）。
    vcase = 0

    def vok(cond: bool, detail: str) -> None:
        """判据段用例的断言。红/不红要精确到判据，但**不逐条挂号**进 done：regress 会把
        done 逐行打印，四十行合成日志用例会把真正的读数淹掉。"""
        nonlocal vcase
        vcase += 1
        if not cond:
            raise RuntimeError(f"smoke 自检失败：{detail}")

    def vlog(*extra: str, drop: str = "") -> str:
        """「全好」启动日志骨架（运行模式类判据的数据源 + 设备现场行）；
        extra 追加行，drop 按子串删行（造"引擎没打这行"的现场）。

        🔴 这里**不含**任何出图行：出图判据的数据源是磁盘（`shot_exists`）与 `/shot` 回包
        （`shot_reply`），日志不参与（P0 截图通路收敛）。
        """
        base = [
            "[0] [info] [main_impl.cppm:169] headless 模式：脱离 SDL/compositor（1280x720）",
            "[0] [info] [utils.cppm:333] Selected rendering GPU: Test GPU (score=1)",
            "[0] [info] [utils.cppm:284] Mesh/task device caps: maxMeshWorkGroupInvocations=256",
            "[0] [info] [vkswapchain.cppm:464] Swapchain extent: 1280x720 (headless, size config)",
            "[0] [info] [main_impl.cppm:277] render scale = 1 → render 1280x720 (swapchain 1280x720)",
            "[0] [info] [main_scene.cppm:828] DGC path: device='Test GPU' graphicsIndirect=false "
            "computeIndirect=true static=true -> 读回重放 (CPU 回退) [cull_replay=cpu]",
        ]
        if drop:
            base = [ln for ln in base if drop not in ln]
        return "\n".join([*base, *extra])

    # ── /state 回包夹具（能力观测批 2：能力判据的唯一数据源）────────────────────
    def vatt(name, w=1280, h=720, built=True, kind="offscreen", fmt="rgba16_sfloat"):
        """能力段的一条附件。rtBuilt 只在图属 RT 两档出现（schema 的 conditional 形态：
        swapchain / depth / buffer 档没有「建没建」可问）。"""
        a = {"name": name, "kind": kind, "format": fmt, "width": w, "height": h}
        if kind in ("offscreen", "depthOffscreen"):
            a["rtBuilt"] = built
        return a

    def vbuiltin():
        """出厂内建 deferred 图的附件名单（门关：无 velocity / ssr_* / taa_*）。"""
        return [vatt("swapchain", kind="swapchain", fmt="inherit"),
                vatt("depth", kind="depth", fmt="inherit"),
                vatt("scene_hdr"), vatt("ao")]

    def vstate(atts=None, passes=None, render=None, fsr=None, drop=""):
        """「全好」/state 回包骨架（出厂档：门关、scale 1、1280x720、FSR 全关）。

        atts 传 list = 整份替换（门附件由用例自己 `vbuiltin() + [vatt(...)]` 拼）；
        drop = 删顶层段名（"capabilities" / "render" / "fsr"）——造"来源整个没了"的现场。
        """
        st = {
            "frame": 8,
            "render": {"windowWidth": 1280, "windowHeight": 720,
                       "renderWidth": 1280, "renderHeight": 720, "scale": 1.0},
            "capabilities": {
                "frame": 8, "dirty": False,
                "attachments": vbuiltin() if atts is None else atts,
                "passes": [
                    {"name": "geometry", "kind": "drawMesh", "state": "opaque", "order": 0},
                    {"name": "light", "kind": "drawLight", "state": "light", "order": 1},
                    {"name": "tonemap", "kind": "drawLight", "state": "tonemap", "order": 2}]},
            "fsr": {"gateOpen": False, "usable": False, "temporalEffective": False,
                    "temporalConfig": False, "jitterWired": False, "jitterPhase": 0},
        }
        if render is not None:
            st["render"] = render
        if fsr is not None:
            st["fsr"] = fsr
        if passes is not None:
            st["capabilities"]["passes"] = passes
        if drop:
            st.pop(drop, None)
        return st

    def fsr_on(**kw):
        """fsr 段「接起来了」档（尺寸默认与出厂 render 段一致；kw 改单键造变异现场）。"""
        f = {"gateOpen": True, "usable": True,
             "renderWidth": 1280, "renderHeight": 720,
             "upscaleWidth": 1280, "upscaleHeight": 720,
             "temporalEffective": False, "temporalConfig": False,
             "jitterWired": False, "jitterPhase": 0}
        f.update(kw)
        return f

    def fsr_off(**kw):
        """fsr 段「没接」（usable = false）档；kw 改单键（造「时域/抖动偷开」的反向现场）。"""
        f = {"gateOpen": False, "usable": False, "temporalEffective": False,
             "temporalConfig": False, "jitterWired": False, "jitterPhase": 0}
        f.update(kw)
        return f

    def vcfg(**kw) -> VerdictCfg:
        """合成 cfg：默认 = 「默认档 + 全好」（图在盘上、1280x720、aa/ssr/velocity 全关、
        回包出厂档），用例只写它要改的那一两个字段。「没拿到回包」显式传 state=None，
        「/shot 没回 file」显式传 shot_reply=None。

        🔴 **默认必须显式把 `rtgi.denoise_shape` 覆写成 false**：velocity 判据读的是
        `set_switch_on(overrides) or lua_bool(STAGING/runtime.lua, "denoise_shape")`，而 2026-11-19
        起出厂 runtime.lua 里它是 true ⟹ 不覆写时「全好」夹具会被判「请求 velocity 但没有该附件」。
        夹具不能跟着出厂默认漂：这里用它自己的「门关」语义，用 `rtgi.denoise_shape=false` 覆写钉死；
        要测门开的用例显式传自己的 `rtgi.denoise_shape=true`（排在默认值之后，后写者生效）。
        """
        default_overrides = ["rtgi.denoise_shape=false"]
        base = dict(expect_file=".smoke/probe.png", shot_exists=True, dims=(1280, 720),
                    shot_reply="/abs/build/kdx/.smoke/probe.png", state=vstate(),
                    overrides=list(default_overrides))
        base.update(kw)
        base["overrides"] = [*default_overrides, *(base["overrides"] or [])]
        return VerdictCfg(**base)

    def shot_reply(name: str) -> str:
        """`/shot` 回包里的 file（writeCapturePng 给的**绝对路径**）。

        gbuf 直读档引擎忽略请求里的 file、名字写死 gbuffer_N.png ⟹ 出图名判据只能问它，
        而"名字口径变了"的形态（多挂字 / 换目录 / 换通道号）都在这一个字符串里（⑥⑭ 组）。
        """
        return "/abs/build/kdx/screenshots/" + name

    # 日志侧夹具：只留**仍在吃日志**的判据所需（运行模式类 + 设备现场）。末尾七行
    # VEL/SSR/SSR_TRACE/TAA/FSR/TEMP_ON/JIT 是引擎今天真发的 RT / FSR 生效行，但批 2 起
    # 它们**只服务一条判据** = 「日志行全在也不许开门、更不许顶替回包」（⑭ 第一条）。
    # 旧判据时代那批"近邻行"夹具（改格式 / 缺 slot / 缺 out slot / 别的 RGBA16F 行顶名
    # 等）随正则一起退役——JSON 按**精确名**匹配附件，行身份锚没有对应物了；等价的新
    # 严格面是「名字前缀相似不算数」「条目缺键必须响」「段被改名必须响」（见 ⑭）。
    NO_VVL = "[0] [warning] [diagnostics_impl.cppm:120] diagnostics: no_vvl = true"
    HAZARD = "[0] [error] [utils.cppm:210] Sync validation: WRITE_AFTER_WRITE hazard detected"
    VVL_ERR = "[0] [error] [utils.cppm:210] VUID-VkCmdPipelineBarrier 01133 违规"
    # 引擎**不再自截**，也就再没有任何"截图已保存"的 info 行；这两条各钉一条反向判据：
    #   · SHOT_SAVED_LEGACY —— 日志说"存了"不许顶替"磁盘上没有"（出图判据只认磁盘）。它现在
    #     长得跟真行一样（同一个落盘模块的名字），承重的那半边因此更硬：不是"旧格式认不出"，
    #     而是"任何一条说存好了的日志都不算数"。
    #   · SHOT_FAIL —— 落盘模块 capture_sink（writeCapturePng 的家）在写盘失败时发的 error 行
    #     （`kdx/capture_sink_impl.cppm` 的 writePng failed），照旧走 errors 通道：图在盘上时
    #     不 fail()，但 errors 非空 = main 判 FAIL。
    SHOT_SAVED_LEGACY = ("[0] [info] [capture_sink_impl.cppm:89] capture_sink: 截图已保存 "
                         "(/abs/.smoke/probe.png) — render 1280x720 / swapchain 1280x720")
    SHOT_FAIL = ("[0] [error] [capture_sink_impl.cppm:308] capture_sink: writePng failed: "
                 "/abs/.smoke/probe.png —— disk full")
    DIAG_OTHER = "[0] [warning] [diagnostics_impl.cppm:62] diagnostics: rpc_port=0 越界（1..65535），回落 8788"
    HAZARD_EDGE = "[0] [info] [shader_impl.cppm:405] compute hazard: a ↔ b（heap 槽 3）由边 'x' 覆盖"
    GATE_NO_VVL = "[0] [warning] [gate_lint_impl.cppm:354] gate_lint[no_vvl]: 本门 inert（验证层被关）"
    VEL = "[0] [info] [render_graph_rtslot.cppm:148] velocity (RGBA16F, 像素单位 prev−cur): 1280x720 slot 5"
    SSR = "[0] [info] [render_graph_rtslot.cppm:195] ssr (RGBA16F, 成片+屏幕空间反射): 1280x720 slot 6"
    SSR_TRACE = ("[0] [info] [render_graph_rtslot.cppm:221] ssr_trace (RGBA16F, premultiplied "
                 "反射贡献, ×0.5 渲染网格): 640x360 slot 7")
    TAA = "[0] [info] [render_graph_rtslot.cppm:123] taa (RGBA16F): 1280x720 out slot 3 / hist slot 4"
    FSR = "[0] [info] [fsr_upscaler_impl.cppm:309] FsrUpscaler: context 就绪（输出槽 8）render=1280x720 upscale=1280x720 vram=12 MiB"
    TEMP_ON = "[0] [info] [main_scene.cppm:687] fsr temporal: 开（配置键 fsr_temporal = true，TAA 在图 = false）"
    JIT = "[0] [info] [main_scene.cppm:139] fsr_jitter: 抖动已接入投影并申报给 FSR（相位 14 = 渲染 1280 / 上屏 720）"

    def vrun(code: int, log: str, cfg: VerdictCfg) -> tuple[str, list[str], list[str]]:
        """跑一遍判据（读数全接进内存），返回 (FAIL 消息, error 行, warning 行)。

        没红 = FAIL 消息为空串。判据段自己崩了（严格取数没拦住就去 .group()）也算红，但报成
        "抛异常"而不是甩裸 traceback——自检的红要说清红在哪。
        """
        out: list[str] = []
        errors: list[str] = []
        warnings: list[str] = []
        try:
            errors, warnings = verdicts(code, log, cfg, say=out.append)
        except SystemExit:
            pass
        except Exception as err:  # noqa: BLE001（判据崩了要报成用例红，不是 traceback）
            out.append(f"[smoke] FAIL: 判据段抛 {type(err).__name__}: {err}")
        msg = next((ln[len("[smoke] FAIL: "):] for ln in out
                    if ln.startswith("[smoke] FAIL: ")), "")
        return msg, errors, warnings

    def vsay(code: int, log: str, cfg: VerdictCfg) -> list[str]:
        """跑判据并返回它**打出来的读数行**——读数也会被当权威读，计数口径同样要钉。"""
        out: list[str] = []
        try:
            verdicts(code, log, cfg, say=out.append)
        except SystemExit:
            pass
        return out

    def must_fail(what: str, needle: str, code: int, log: str, cfg: VerdictCfg) -> None:
        """断言这份合成数据**会红**，且红在 needle 点名的那条判据上。

        🔴 needle 不可省：首条失败即退出，某条判据被改坏后完全可能是**别的**判据先红，
        只断言"红了"就是假绿。
        """
        msg, _, _ = vrun(code, log, cfg)
        vok(needle in msg, f"{what}：应红在 {needle!r}，实得 {msg[:80]!r}")

    def must_pass(what: str, code: int, log: str, cfg: VerdictCfg) -> None:
        """断言这份合成数据**不该红**（阳性锚点 / 各条"正确放行"的档）。"""
        msg, _, _ = vrun(code, log, cfg)
        vok(not msg, f"{what}：不该红，却红在 {msg[:80]!r}")

    # ① 阳性锚点：先证明"全好"不红。没有它，下面全部"会红"的用例都是廉价满足的
    #    （判据被改成恒真时，只有这条会红）。
    msg, errs, warns = vrun(0, vlog(), vcfg())
    vok(not msg and not errs and not warns,
        f"阳性锚点不成立：全好的默认档被判红（FAIL={msg[:60]!r} errors={errs} warnings={warns}）")

    # ② 引擎非零退出。顺序契约（批 2 版）：非零退出**先于**缺图与缺回包报出——引擎崩了
    #    的时候缺图缺回包都是果不是因，归因必须落在真因上。
    must_fail("引擎非零退出必须红", "引擎非零退出", 1, vlog(), vcfg())
    must_fail("非零退出优先于缺图", "引擎非零退出", 1, vlog(), vcfg(shot_exists=False))
    must_fail("非零退出优先于缺回包", "引擎非零退出", 1, vlog(), vcfg(state=None))

    # ③ errors 通道（不走 fail() 的最后一条判据：main 据 errors 非空打 FAIL 并返回 1）
    msg, errs, _ = vrun(0, vlog(drop="headless 模式"), vcfg())
    vok(not msg and any("headless" in e for e in errs),
        "缺 headless 行必须计入 errors——那是「本次没跑在 headless 上」的唯一判据")
    msg, errs, _ = vrun(0, vlog(VVL_ERR), vcfg())
    vok(not msg and len(errs) == 1, f"[error] 级日志行必须计入 errors（实得 {errs}）")
    must_pass("--sync 档 hazard 不 fail，只计入 errors", 0, vlog(HAZARD), vcfg(sync=True))

    # ④ 同步验证档的**生效**核对：no_vvl = true 时 errors=0 是假的干净
    must_fail("--sync 撞 no_vvl 必须红", "验证层没启用", 0, vlog(NO_VVL), vcfg(sync=True))
    must_pass("no_vvl 只在 --sync 档算红（默认档不核）", 0, vlog(NO_VVL), vcfg())

    # ⑤ 出图：判据的数据源 = **磁盘上那个文件在不在**（`/shot` 交没交图没有更近的口径）。
    #    🔴 迁移前这里是「日志说存了 + 磁盘上真有，两者缺一都算没出图」；引擎不再自截后
    #    日志那条判据**没有对应物**，而它的承重半边（"日志行不等于文件在"）由下面那条
    #    反向用例保住：旧的「截图已保存」行**不许**顶替"磁盘上没有"——把判据改回"看日志"
    #    就红在这里。（⑭ 组另有一条：error 级的「截图失败」行仍走 errors 通道，不走磁盘判据。）
    must_fail("磁盘上没有那张图必须红", "没拿到截图", 0, vlog(), vcfg(shot_exists=False))
    must_fail("旧的「截图已保存」日志行不许顶替磁盘判据", "没拿到截图", 0,
              vlog(SHOT_SAVED_LEGACY), vcfg(shot_exists=False))
    must_pass("日志里没有出图行不影响判据（引擎走 /shot，不再自截）", 0, vlog(), vcfg())
    must_fail("截图尺寸 ≠ 后缓冲必须红", "回读链路与交换链对不上", 0, vlog(), vcfg(dims=(800, 600)))
    must_fail("--size 请求了实得却是别的", "实得 1280x720", 0, vlog(), vcfg(size=(800, 600)))

    # ⑥ gbuf 直读档：出图名与尺寸基准都换（引擎忽略请求里的 file ⟹ 出图名判据读 `/shot`
    #    回包的 file；尺寸基准 render_grid 批 2 起来自回包）
    must_pass("gbuf 档出图名对上就不红", 0, vlog(),
              vcfg(gbuf=3, expect_file="screenshots/gbuffer_3.png",
                   shot_reply=shot_reply("gbuffer_3.png")))
    #    回包没有 file（RPC 层没交上来）与"交上来的是别的通道/别的名字"都必须红——
    #    这一档磁盘上可能留着**上一次别的通道**的同名旧图，只问"在不在"就会认错图。
    must_fail("gbuf 档没有 /shot 回包必须红", "出图路径不是 gbuffer_3.png",
              0, vlog(), vcfg(gbuf=3, expect_file="screenshots/gbuffer_3.png",
                              shot_reply=None))
    must_fail("gbuf 档回包是别的通道必须红（磁盘上那张是上一次的）", "出图路径不是 gbuffer_3.png",
              0, vlog(), vcfg(gbuf=3, expect_file="screenshots/gbuffer_3.png",
                              shot_reply=shot_reply("gbuffer_2.png")))
    #    gbuf 档的尺寸判据基准是**渲染网格**，拿后缓冲判它 = 在合法档上误杀（needle 换掉
    #    就证明它红在 gbuf 那条而不是后缓冲那条 = 两条判据的分档确实生效）
    must_fail("gbuf 出图 ≠ 渲染网格必须红", "gbuf 直读的是渲染分辨率",
              0, vlog(), vcfg(gbuf=3, expect_file="screenshots/gbuffer_3.png",
                              shot_reply=shot_reply("gbuffer_3.png"), dims=(640, 360)))
    must_fail("gbuf 档 --size 没落到渲染网格必须红", "--size 没生效",
              0, vlog(), vcfg(gbuf=1, expect_file="screenshots/gbuffer_1.png",
                              shot_reply=shot_reply("gbuffer_1.png"), size=(800, 600)))
    must_pass("gbuf 档 --size 落到渲染网格就不红（丢掉不等号必须红在这里）", 0,
              vlog(), vcfg(gbuf=1, expect_file="screenshots/gbuffer_1.png",
                           shot_reply=shot_reply("gbuffer_1.png"), size=(1280, 720)))

    # ⑦ render_scale：请求 ≠ 生效（patch 只保证"配置里写了"）+ render 段的来源核对
    must_fail("render 段缺 scale 键必须红（口径来源坏，缺键是错）", "缺键 'scale'",
              0, vlog(), vcfg(state=vstate(render={"windowWidth": 1280, "windowHeight": 720,
                                                    "renderWidth": 1280, "renderHeight": 720})))
    must_fail("render 段整个没了必须红（来源没了 ≠ 尺寸不用核）", "缺键 'render'",
              0, vlog(), vcfg(state=vstate(drop="render")))
    must_fail("请求 0.5 生效 1.0 必须红", "引擎实际生效 1.0", 0, vlog(), vcfg(render_scale=0.5))
    must_pass("请求 1.0 生效 1.0 不红（上一条的红不是恒真）", 0, vlog(), vcfg(render_scale=1.0))

    # ⑧ velocity（aa=fsr 派生）：双向核对（门开必须有附件**且建了**、门关不许有附件）。
    #    旧「图形态不支持」warn 的逃生门用例（S3-C 反转）随日志数据源一起退役——现在连
    #    "文案匹配"这条通道都不存在，⑭ 第一条更强：日志行**全在**也不顶替回包。
    must_fail("请求 velocity（aa=fsr 隐含）但能力段没有", "请求 velocity（来源 = aa=fsr",
              0, vlog(), vcfg(aa_eff="fsr"))
    must_fail("velocity 在图但 rtBuilt=false 必须红（声明≠建了）", "rtBuilt = false",
              0, vlog(), vcfg(aa_eff="fsr",
                              state=vstate(atts=vbuiltin() + [vatt("velocity", built=False)])))
    must_fail("门关不拢：默认档却见 velocity 附件", "却见 velocity 附件",
              0, vlog(), vcfg(state=vstate(atts=vbuiltin() + [vatt("velocity")])))
    must_fail("velocity ≠ 渲染网格必须红", "速度场必须与深度同网格",
              0, vlog(), vcfg(aa_eff="fsr",
                              state=vstate(atts=vbuiltin() + [vatt("velocity", w=640, h=360)],
                                           fsr=fsr_on())))
    #    债-129 S2.5-C：`--set velocity_field=true` **不再是开门来路**（键已撤并）——
    #    velocity 附件出现而 aa 非 fsr 必须红（原 must_pass「--set 开 velocity 也算门开」
    #    随撤并反转）。
    must_fail("--set velocity_field=true 不再是开门来路（S2.5-C 撤并）", "却见 velocity 附件",
              0, vlog(), vcfg(overrides=["velocity_field=true"],
                              state=vstate(atts=vbuiltin() + [vatt("velocity")])))

    # ⑨ ssr：门开必须 trace + apply **两个附件都在且都建了**（只缺一个 = 半条链，图能跑
    #    但结果错，单条判据抓不住）。旧行名 "ssr" = apply pass 的 RT 行，**附件名是
    #    ssr_applied**——这条映射在 C++ 侧 ensureSsrAppliedSlot 与 ssr plan（`planSsr`）里，
    #    别读成"少迁了一条正则"。
    must_fail("请求 ssr 只建了一半必须红（trace 缺）", "请求 ssr（",
              0, vlog(), vcfg(ssr=True, state=vstate(atts=vbuiltin() + [vatt("ssr_applied")])))
    must_fail("请求 ssr 只建了一半必须红（apply 缺）", "请求 ssr（",
              0, vlog(), vcfg(ssr=True, state=vstate(atts=vbuiltin() + [vatt("ssr_trace", w=640, h=360)])))
    must_fail("门关不拢：默认档却见 ssr(apply) 附件", "却见 ssr 附件",
              0, vlog(), vcfg(state=vstate(atts=vbuiltin() + [vatt("ssr_applied")])))
    must_fail("门关不拢：默认档却见 ssr_trace 附件", "却见 ssr 附件",
              0, vlog(), vcfg(state=vstate(atts=vbuiltin() + [vatt("ssr_trace", w=640, h=360)])))
    must_fail("ssr 附件齐而一张没建（rtBuilt 半边）必须红", "rtBuilt = false",
              0, vlog(), vcfg(ssr=True, state=vstate(atts=vbuiltin() + [
                  vatt("ssr_applied"), vatt("ssr_trace", w=640, h=360, built=False)])))
    must_fail("ssr(apply) ≠ 渲染网格必须红", "apply 的消费者",
              0, vlog(), vcfg(ssr=True, state=vstate(atts=vbuiltin() + [
                  vatt("ssr_applied", w=640, h=360), vatt("ssr_trace", w=640, h=360)])))
    must_fail("ssr_trace ≠ 半渲染网格必须红", "半渲染网格",
              0, vlog(), vcfg(ssr=True, state=vstate(atts=vbuiltin() + [
                  vatt("ssr_applied"), vatt("ssr_trace", w=1280, h=720)])))
    must_pass("ssr 两附件齐且尺寸对就不红", 0, vlog(),
              vcfg(ssr=True, state=vstate(atts=vbuiltin() + [
                  vatt("ssr_applied"), vatt("ssr_trace", w=640, h=360)])))
    #    对齐档场景（P0-A2）：config-base 的 runtime.lua 自带 `ssr = { enabled = true }`，
    #    命令行**没有** --ssr。main 从 staging 读出生效事实后传 ssr=True ⟹ 期望开：
    #    两个附件齐 = 不红；缺附件仍必须红。旧代码只从 argv 推，会把这一档的正确行为报成
    #    「默认档却见 ssr 附件」（门开读成门关）。
    must_pass("config-base 自带 ssr=true（无 --ssr）⟹ 期望开，附件齐不红", 0, vlog(),
              vcfg(ssr=True, state=vstate(atts=vbuiltin() + [
                  vatt("ssr_applied"), vatt("ssr_trace", w=640, h=360)])))
    must_fail("config-base 自带 ssr=true 但附件没落图必须红（正向臂不退）", "请求 ssr（",
              0, vlog(), vcfg(ssr=True))
    #    config-base ssr=true 被 `--set ssr.enabled=false` 压回关（后写者赢，文件级证据见
    #    ④‴）：生效事实 = 关 ⟹ 图里还出现 ssr 附件就是门关不拢，必须红。
    must_fail("config-base ssr=true 但 --set ssr.enabled=false ⟹ 期望关，见附件仍红",
              "却见 ssr 附件", 0, vlog(),
              vcfg(ssr=False, overrides=["ssr.enabled=false"],
                   state=vstate(atts=vbuiltin() + [
                       vatt("ssr_applied"), vatt("ssr_trace", w=640, h=360)])))
    must_pass("config-base ssr=true 但 --set ssr.enabled=false 且图里没有附件 = 不红",
              0, vlog(), vcfg(ssr=False, overrides=["ssr.enabled=false"]))
    #    ×0.5 的口径是 **floor**（= C++ scaleRtExtent）：偶数网格上 floor 与 ceil 相同，
    #    只有奇数网格能区分二者 ⟹ 1279×719 的渲染网格上 trace 必须恰为 639×359。
    must_pass("ssr_trace 的 ×0.5 是 floor 不是 ceil（奇数网格上才分得出）", 0, vlog(),
              vcfg(ssr=True, dims=(1279, 719), state=vstate(
                  render={"windowWidth": 1279, "windowHeight": 719,
                          "renderWidth": 1279, "renderHeight": 719, "scale": 1.0},
                  atts=[vatt("swapchain", w=1279, h=719, kind="swapchain", fmt="inherit"),
                        vatt("depth", w=1279, h=719, kind="depth", fmt="inherit"),
                        vatt("scene_hdr", w=1279, h=719), vatt("ao", w=1279, h=719),
                        vatt("ssr_applied", w=1279, h=719), vatt("ssr_trace", w=639, h=359)])))

    # ⑩ aa=fsr：正向 = usable 或「门开着但接不起来」（gateOpen ∧ ¬usable）；反向 = 门关
    #    不许 usable。velocity 附件是 aa=fsr 的隐含依赖 ⟹ 这几档都要把 velocity 拼齐，
    #    否则红在 velocity 那条而不是 fsr 那条（needle 会替你抓到串门）。
    must_fail("请求 --aa fsr 门没开也没 context", "但引擎门没开",
              0, vlog(), vcfg(aa_eff="fsr", state=vstate(atts=vbuiltin() + [vatt("velocity")])))
    must_pass("引擎「开门但接不起来」降级档放行（gateOpen ∧ ¬usable）", 0, vlog(),
              vcfg(aa_eff="fsr", state=vstate(atts=vbuiltin() + [vatt("velocity")],
                                             fsr=fsr_off(gateOpen=True))))
    must_fail("门关不拢：默认档却构造了 FSR context", "却构造了 FSR context",
              0, vlog(), vcfg(state=vstate(fsr=fsr_on())))
    must_fail("FSR render ≠ 渲染网格必须红", "FSR render=640x360",
              0, vlog(), vcfg(aa_eff="fsr", state=vstate(
                  atts=vbuiltin() + [vatt("velocity")],
                  fsr=fsr_on(renderWidth=640, renderHeight=360))))
    must_pass("aa=fsr 纯空间臂全好就不红", 0, vlog(),
              vcfg(aa_eff="fsr", state=vstate(atts=vbuiltin() + [vatt("velocity")], fsr=fsr_on())))
    must_pass("aa=fsr 时域+抖动臂全好就不红", 0, vlog(),
              vcfg(aa_eff="fsr", fsr_temporal=True, fsr_jitter=True,
                   state=vstate(atts=vbuiltin() + [vatt("velocity")],
                                fsr=fsr_on(temporalEffective=True, temporalConfig=True,
                                           jitterWired=True, jitterPhase=14))))
    must_fail("fsr 段整个没了必须红（来源没了 ≠ FSR 没开）", "缺键 'fsr'",
              0, vlog(), vcfg(state=vstate(drop="fsr")))

    # ⑪ aa=taa：出厂默认是 aa="off"，门关不拢时出厂默认图的含义就变了（旧行一行报两个
    #    槽 = 两张 RT 同生同建 ⟹ 新形态是 taa_out 与 taa_hist **两条目**）。
    must_fail("请求 --aa taa 但能力段没有 taa 附件", "TAA pass 静默没进图",
              0, vlog(), vcfg(aa_eff="taa"))
    must_fail("请求 --aa taa 只有 taa_out（hist 缺）必须红", "TAA pass 静默没进图",
              0, vlog(), vcfg(aa_eff="taa", state=vstate(atts=vbuiltin() + [vatt("taa_out")])))
    must_fail("门关不拢：默认档却建了 taa 附件", "却建了 taa 附件",
              0, vlog(), vcfg(state=vstate(atts=vbuiltin() + [vatt("taa_out"), vatt("taa_hist")])))
    must_pass("aa=taa + clip 建了就不红", 0, vlog(),
              vcfg(aa_eff="taa", clip=13, state=vstate(atts=vbuiltin() + [
                  vatt("taa_out"), vatt("taa_hist")])))
    #    对齐档场景（P0-A2）：config-base 的 runtime.lua 自带 `aa = "taa"`，命令行**没有** --aa。
    #    main 从 staging 读出生效 aa 后传 aa_eff="taa" ⟹ 期望 taa 开；taa 附件在 = 不红。
    #    旧代码只从 argv 推（aa=None）⟹ 反向判据把这一档的正确行为报成「却建了 taa 附件」。
    must_pass('config-base aa="taa"（无 --aa）⟹ 期望 taa 开', 0, vlog(),
              vcfg(aa_eff="taa", state=vstate(atts=vbuiltin() + [
                  vatt("taa_out"), vatt("taa_hist")])))
    must_fail('config-base aa="taa" 但 taa 附件没落图必须红（正向臂不退）', "TAA pass 静默没进图",
              0, vlog(), vcfg(aa_eff="taa"))
    must_pass('--set aa="taa" 也算门开', 0, vlog(),
              vcfg(aa_eff="taa", overrides=['aa="taa"'], state=vstate(atts=vbuiltin() + [
                  vatt("taa_out"), vatt("taa_hist")])))

    # ⑫ fsr 时域/抖动调参：读**生效**（temporalEffective / jitterWired）而不是读请求；
    #    两条判据的口径故意不对称（正向只认具名旗标，反向认 --set 等价来路）。
    must_fail("请求 --fsr-temporal 但引擎判关", "vendor 时域没开",
              0, vlog(), vcfg(aa_eff="fsr", fsr_temporal=True,
                              state=vstate(atts=vbuiltin() + [vatt("velocity")],
                                           fsr=fsr_on(temporalConfig=True))))
    must_fail("门关不拢：默认档却开着 vendor 时域", "却开着 vendor 时域",
              0, vlog(), vcfg(state=vstate(fsr=fsr_off(temporalEffective=True,
                                                       temporalConfig=True))))
    must_pass("--set fsr.temporal=true 是合法开法（反向认两条来路）", 0, vlog(),
              vcfg(aa_eff="fsr", overrides=['aa="fsr"', "fsr.temporal=true"],
                   state=vstate(atts=vbuiltin() + [vatt("velocity")],
                                fsr=fsr_on(temporalEffective=True, temporalConfig=True))))
    must_fail("请求 --fsr-jitter 但抖动没接进投影", "抖动静默没接",
              0, vlog(), vcfg(aa_eff="fsr", fsr_temporal=True, fsr_jitter=True,
                              state=vstate(atts=vbuiltin() + [vatt("velocity")],
                                           fsr=fsr_on(temporalEffective=True,
                                                      temporalConfig=True))))
    must_fail("门关不拢：默认档却把抖动接进投影", "却把抖动接进了投影",
              0, vlog(), vcfg(state=vstate(fsr=fsr_off(jitterWired=True, jitterPhase=14))))
    must_pass("--set fsr.jitter=true 是合法开法（反向认两条来路）", 0, vlog(),
              vcfg(aa_eff="fsr", overrides=['aa="fsr"', "fsr.jitter=true"],
                   state=vstate(atts=vbuiltin() + [vatt("velocity")],
                                fsr=fsr_on(jitterWired=True, jitterPhase=14))))

    # ⑬ 旗标守卫（不在判据段里，但同为 fail() 判据；拆出来之前同样零条断言）
    def guard_msg(**kw) -> str:
        out: list[str] = []
        try:
            guard_flags(kw.get("clip"), kw.get("aa"), kw.get("temporal", False),
                        kw.get("jitter", False), aa_eff=kw.get("aa_eff"), say=out.append)
        except SystemExit:
            pass
        return next((ln[len("[smoke] FAIL: "):] for ln in out
                     if ln.startswith("[smoke] FAIL: ")), "")

    def guard_fail(what: str, needle: str, **kw) -> None:
        msg = guard_msg(**kw)
        vok(needle in msg, f"{what}：应红在 {needle!r}，实得 {msg[:80]!r}")

    def guard_ok(what: str, **kw) -> None:
        msg = guard_msg(**kw)
        vok(not msg, f"{what}：不该红，却红在 {msg[:80]!r}")

    guard_fail("--clip 不配 --aa taa 必须红", "--clip 必须配 --aa taa", clip=13)
    guard_fail("--fsr-temporal 不配 --aa fsr 必须红", "是 aa=fsr 的子选项", temporal=True)
    guard_fail("--fsr-jitter 不配 --fsr-temporal 必须红", "--fsr-jitter 必须配 --fsr-temporal",
               aa="fsr", jitter=True)
    guard_ok("--clip 配 aa=taa 放行", clip=13, aa="taa")
    guard_ok('aa_eff 来自 --set 时 --fsr-temporal 合法（护栏不挡等价来路）',
             temporal=True, aa=None, aa_eff="fsr")

    # ⑭ 来源坏 / 严格性 —— **批 2 的本体收获**，前三条是旧夹具形态写不出来的：
    #    旧形态只能表达"这行文案在/不在"，表达不了"来源整个没了"。
    must_fail("回包整个没拿到而日志行全在 ⟹ 必须红（硬规则 3：不许回落捞日志）",
              "没拿到 /state 回包",
              0, vlog(VEL, SSR, SSR_TRACE, TAA, FSR, TEMP_ON, JIT), vcfg(state=None))
    must_fail("回包里整个 capabilities 段不存在 ⟹ 必须红（硬规则 2）", "缺键 'capabilities'",
              0, vlog(), vcfg(state=vstate(drop="capabilities")))
    must_fail("能力段字段改名（attachments → rts）⟹ 必须红（缺键是错，不回落默认）",
              "缺键 'attachments'",
              0, vlog(), vcfg(state={**vstate(), "capabilities": {
                  "frame": 8, "dirty": False, "rts": vbuiltin(),
                  "passes": vstate()["capabilities"]["passes"]}}))
    must_fail("passes 段改名 ⟹ 必须红（判据不读它的内容，但回包契约里它在场）", "缺键 'passes'",
              0, vlog(), vcfg(state={**vstate(), "capabilities": {
                  "frame": 8, "dirty": False, "attachments": vbuiltin(), "passList": []}}))
    must_fail("门附件条目缺 rtBuilt（字段改名）⟹ 必须红", "缺键 'rtBuilt'",
              0, vlog(), vcfg(ssr=True, state=vstate(atts=vbuiltin() + [
                  {"name": "ssr_applied", "kind": "offscreen", "format": "rgba16_sfloat",
                   "width": 1280, "height": 720},
                  vatt("ssr_trace", w=640, h=360)])))
    must_fail("attachments 不是数组 ⟹ 必须红（来源形状变了不猜）", "应为数组",
              0, vlog(), vcfg(state={**vstate(), "capabilities": {
                  "frame": 8, "dirty": False, "attachments": {"velocity": {}}, "passes": []}}))
    must_fail("附件条目缺 name ⟹ 必须红（静默跳过 = 名单整个没了伪装成什么都没开）", "缺 name 键",
              0, vlog(), vcfg(state=vstate(atts=vbuiltin() + [{"kind": "offscreen"}])))
    must_fail("附件名精确匹配：velocity_x 不算 velocity（前缀相似不开门）", "请求 velocity（来源 = aa=fsr",
              0, vlog(), vcfg(aa_eff="fsr", state=vstate(atts=vbuiltin() + [vatt("velocity_x")])))
    must_fail("fsr usable=true 而尺寸键被改名 ⟹ 必须红（conditional 字段该有必在）",
              "缺键 'renderWidth'",
              0, vlog(), vcfg(aa_eff="fsr", state=vstate(
                  atts=vbuiltin() + [vatt("velocity")],
                  fsr={"gateOpen": True, "usable": True, "renderW": 1280, "renderHeight": 720,
                       "upscaleWidth": 1280, "upscaleHeight": 720, "temporalEffective": False,
                       "temporalConfig": False, "jitterWired": False, "jitterPhase": 0})))
    #    运行模式类判据的近邻行用例（数据源仍是日志，P0 不动它们）：
    #    「writePng failed」是落盘模块 capture_sink（writeCapturePng 的家）发的 error 行：
    #    图在盘上时它**不**触发 fail()（出图判据看磁盘），但必须进 errors —— 那条通道是
    #    main 打 `结果 : FAIL` 的唯一依据，把它读成"日志行不算数"就丢了一半判据。
    msg, errs, _ = vrun(0, vlog(SHOT_FAIL), vcfg())
    vok(not msg and len(errs) == 1 and any("writePng failed" in e for e in errs),
        f"落盘 error 行须走 errors 通道而不是出图判据（msg={msg[:40]!r} errs={errs}）")
    must_pass("--sync 档下非 no_vvl 的 diagnostics 行不该红", 0, vlog(DIAG_OTHER), vcfg(sync=True))
    must_pass("--size 请求且实得一致就不红（丢掉不等号必须红在这里）", 0, vlog(), vcfg(size=(1280, 720)))
    must_fail("出图名后面多挂了字（口径形态变了）必须红", "出图路径不是 gbuffer_3.png",
              0, vlog(), vcfg(gbuf=3, expect_file="screenshots/gbuffer_3.png",
                              shot_reply="/abs/screenshots/gbuffer_3.png — 1280x720"))
    must_pass("gate_lint 提到 no_vvl 不算「验证层没启用」（判据锚在 diagnostics: 行）", 0,
              vlog(GATE_NO_VVL), vcfg(sync=True))
    #    hazard 计数是 --sync 档的核心读数，放宽成数 "hazard" 子串就会被"已覆盖的边"那行喂饱
    readout = vsay(0, vlog(HAZARD, HAZARD_EDGE), vcfg(sync=True))
    vok(any(ln.startswith("同步验证: hazard 1 条") for ln in readout),
        f"hazard 计数只准数真 hazard（引擎另有一行 'compute hazard: … 由边 … 覆盖' 不是 hazard）：{readout}")
    #    能力核对自证行：PASS 现场必须打出「数据源 = RPC」的读数（"这次真的读到能力段了"
    #    必须可归因，不是静默跳过了核对）
    readout = vsay(0, vlog(), vcfg())
    vok(any(ln.startswith("能力核对: frame=8") and "数据源 = RPC" in ln for ln in readout),
        f"能力核对必须打自证读数（数据源可归因）：{readout}")

    done.append(f"判据段 verdicts：{vcase} 个合成用例逐条钉住（阳性锚点 + 每条 fail() 会红、"
                "每条放行档不红；批 2 新增「来源整个没了 / 字段改名 / 日志行不许顶替回包」，"
                "P0 新增「日志行不许顶替磁盘出图判据 / 出图名只认 /shot 回包」）")

    # ⑮ 陈旧产物检查（guard_freshness）：三态（拦 / 放行 / 豁免降级）+ 反向用例。
    #    为什么这组必须存在：2026-10-19 的假阴性（哨兵没编进 SPV、截图与正常渲染逐像素相同、
    #    末尾照样 `结果: PASS`）就是"只提示不拦"放出来的。把拦截条件改成恒不触发的哪天，
    #    下面"必须拦"的三条要当场红。
    def fresh_out(stale_spv=(), stale_src=(), allow_stale=False) -> tuple[str, list[str]]:
        """跑一遍检查 → (FAIL 消息, 全部输出行)；没红 = FAIL 消息为空串。"""
        out: list[str] = []
        try:
            guard_freshness(list(stale_spv), list(stale_src), allow_stale=allow_stale,
                            say=out.append)
        except SystemExit:
            pass
        return next((ln[len("[smoke] FAIL: "):] for ln in out
                     if ln.startswith("[smoke] FAIL: ")), ""), out

    STALE_SPV = "light.frag.spv 旧于 kdx/shaders/shadow.slang"
    # 新鲜（两份清单都空）⟹ 不红、也不多打一行
    msg, out = fresh_out()
    vok(not msg and not out, f"全新鲜不该红、不该有输出：msg={msg!r} out={out}")
    # 陈旧 SPV ⟹ 拦，且消息里点名到具体条目（只说"陈旧"不说是哪条 = 用户不知道该修哪个）
    msg, _ = fresh_out(stale_spv=[STALE_SPV])
    vok("陈旧 SPV" in msg and STALE_SPV in msg, f"陈旧 SPV 必须拦且点名条目：{msg[:80]!r}")
    # 二进制早于 .cppm 源 ⟹ 二进制里没有那次改动，同一个病，也必须拦
    msg, _ = fresh_out(stale_src=["kdx/ecs/foo.cppm"])
    vok("kdx/ecs/foo.cppm" in msg, f"二进制早于 .cppm 源必须拦：{msg[:80]!r}")
    # 清单读不到（stale_shaders 把"缺失"也做成一条）⟹ 拦——跳过会被读成"着色器是新的"
    msg, _ = fresh_out(stale_spv=["shader_deps.txt 缺失（随 shader_dep_check 生成）——先 just build"])
    vok("shader_deps.txt" in msg, f"清单缺失必须拦：{msg[:80]!r}")
    # 豁免旗标 ⟹ 降级为提示：不红，但注意行与豁免行都要在输出里（一声不吭地放行 = 又回到老病）
    msg, out = fresh_out(stale_spv=[STALE_SPV], allow_stale=True)
    vok(not msg and any("陈旧 SPV" in ln for ln in out)
        and any("--allow-stale" in ln for ln in out),
        f"--allow-stale 应降级为提示且留痕：msg={msg!r} out={out}")
    # 反向用例（输入**非空**，不是"空清单恒真"那种假断言）：configs/*.lua 与 .slang 比
    # 二进制新只提示不拦——配置是启动时现读的、.slang 的产物是 SPV（已按 SPV 清单单独核过）。
    # 钉住这条，"清单非空即拦"的一刀切改法会红在这里。
    msg, out = fresh_out(stale_src=["configs/runtime.lua", "kdx/shaders/shadow.slang"])
    vok(not msg and any("二进制早于源" in ln for ln in out),
        f"配置/着色器源比二进制新不该拦、但注意行要在：msg={msg!r} out={out}")
    done.append("陈旧产物检查 guard_freshness：三态（拦/放行/豁免降级）+ 反向用例（非空但无害）逐条钉住")

    # ⑯ 出图像素自检（债-141 工作包 2）：钳位 + 曝光带。
    #    为什么这组必须存在：本债的原始失效形态是「全白帧上 smoke/test/regress 全绿 8 天」，
    #    而当时的判据一条都**看不见像素**。新判据若自己没有用例，下一个改它的人同样看不见
    #    "它已经瞎了"——判据工具自己要有自检（skill `kdx-test-discipline` 最后一条）。
    #    变异红线（改坏下面任何一处，必须有一条用例红，答不出就是摆设）：
    #      · `regress.CLAMP_WHITE_MAX` 调大（0.99）→ ⑯「92% 案发档」用例红（**全白 100% 那条
    #        不会红**：1.0 ≥ 0.99 照样成立，所以阈值宽度必须由案发档那条钉）
    #      · `image_verdict` 里钳位那条被挪到 `if not judge_band: return` **之后**
    #        （= 带覆盖时钳位也免检）→ ⑯「只报不判档下钳位仍须红」红
    #      · 黑侧的 `judge_black=judge_band` 接线改成恒 True → ⑯「非交付档全黑出声不红」红
    #        （误杀 `just ssr-target` 那类靶档）；改成恒 False → ⑯「全黑必须红在钳位」红
    #        （放过交付帧黑屏）。对称判据的每一半边各一条，别"顺手统一"
    #      · `BAND_P50` 上界改成 255（= 放弃判定）→ ⑯「×2 灵敏度臂」红
    #      · `BAND_P50` 下界改成 0 / `BAND_P95` 上界改成 255 → ⑯ 的四条边界用例红
    #      · `band_mode` 的「带覆盖只报不判」被改成「永远判」→ ⑯ 的 --set 档用例红
    #      · `band_mode` 把 `--size` 也算成覆盖 → ⑯ 的「--size 不算覆盖」用例红
    import regress as _rg  # 延迟 import：循环 import 的理由见 image_verdict 的注释

    def _img_px(vals: list[int], nch: int = 4) -> "_rg.Png":
        """按逐像素亮度造图（R=G=B=v，A=255）——分位数由**构造**给定，不抄判据实现。"""
        px = bytearray()
        for v in vals:
            px += bytes([v, v, v, 255])[:nch]
        return _rg.Png(len(vals), 1, nch, bytes(px), ())

    def _split(lo: int, hi: int) -> "_rg.Png":
        """900 像素亮度 lo + 100 像素 hi ⟹ 最近秩下 p50 = lo、p95 = hi（n = 1000）。"""
        return _img_px([lo] * 900 + [hi] * 100)

    def img_run(png, *, judge_band: bool, judge_black: bool | None = None,
                note: str = "") -> tuple[str, list[str]]:
        """跑一遍出图自检 → (FAIL 消息, 全部输出行)；没红 = FAIL 消息为空串。"""
        out: list[str] = []
        try:
            image_verdict(png, judge_band=judge_band, judge_black=judge_black,
                          band_note=note, say=out.append)
        except SystemExit:
            pass
        return next((ln[len("[smoke] FAIL: "):] for ln in out
                     if ln.startswith("[smoke] FAIL: ")), ""), out

    # 夹具先回读自证（skill 的「锚点自己要先回读」）：构造的分布必须**真的**给出想要的
    # 分位数，否则下面每一条"带红/带绿"验的都是一个不存在的输入。
    # round(…, 3) 只给浮点（0.2126·56 + 0.7152·56 + 0.0722·56 = 55.99999999999999），
    # 判据本体吃的是**未取整**的分位值，这里只是把夹具的期望写成能精确比较的形态。
    def _p2(png) -> tuple[float, ...]:
        return tuple(round(v, 3) for v in _rg.luma_percentiles(png))

    vok(_p2(_split(56, 231)) == (56.0, 231.0) and _p2(_split(95, 244)) == (95.0, 244.0),
        f"曝光带夹具自证：应为 (56,231)/(95,244)，实得 {_p2(_split(56, 231))} / {_p2(_split(95, 244))}")

    # 阳性锚点：出厂交付读数（实测 p50 55.7 / p95 231.1 的整数化）不该红。没有这条，
    # 上面与下面全部"会红"的用例都是廉价满足的（判据被改成恒真时只有它会红）。
    msg, out = img_run(_split(56, 231), judge_band=True)
    vok(not msg, f"出厂交付读数不该红，却红在 {msg[:80]!r}")
    vok(any(ln.startswith("画面   : 纯白 0.000% 纯黑 0.000%") and "p50=56.0" in ln
            and "p95=231.0" in ln for ln in out),
        f"出图自检必须打读数行（钳位占比 + 分位数；只报不判时同样要打）：{out}")

    # 钳位 = 债-141 的原病本体（阳性锚点）：全白 / 全黑必须红，且红在钳位那一条
    msg, _ = img_run(_img_px([255] * 100), judge_band=True)
    vok("零分辨力（钳位）" in msg and "纯白 100.000%" in msg, f"全白必须红在钳位：{msg[:80]!r}")
    msg, _ = img_run(_img_px([0] * 100), judge_band=True)
    vok("零分辨力（钳位）" in msg and "纯黑 100.000%" in msg, f"全黑必须红在钳位：{msg[:80]!r}")
    # 案发档（阈值宽度绑**实机读数**，不绑抽象边界）：92% 纯白必须红。为什么不能只有全白
    # 那两条：它们是字面 100%，把阈值放宽到 0.99 照样绿；而实机过曝帧从来不是字面 100%
    # （2026-10-27 本机 `--set scene:exposure=1000` 测得纯白 **91.592%**）。
    msg, _ = img_run(_img_px([255] * 920 + [128] * 80), judge_band=True)
    vok("零分辨力（钳位）" in msg and "纯白 92.000%" in msg,
        f"92% 纯白（案发档实测 91.592%）必须红在钳位：{msg[:80]!r}")
    # 归因顺序（首条失败即退出）：12% 纯白在判定档下**两条都会红**（白占比 ≥10% ⟹ p95 必为
    # 255，见 image_verdict 的实测关系），但必须先红在钳位上——"p95 出界"只说"偏亮"，钳位
    # 才说"这张图不能当底"。把两条判据的先后换掉，这条红（needle 抓到串门）。
    msg, _ = img_run(_img_px([255] * 120 + [56] * 880), judge_band=True)
    vok(msg.startswith("画面零分辨力（钳位）") and not msg.startswith("曝光带出界"),
        f"12% 纯白必须红在钳位而不是带：{msg[:80]!r}")
    # 🔴 钳位**不受 judge_band 管辖**（「带覆盖时只报不判」只降级带，不降级钳位）。把
    #    image_verdict 的接线改成"只判带"，上面两条照样红——是这一条把两者分开：缺它，
    #    任何一次 `--set` 都会顺手把钳位也关掉（正是本债要消灭的绕法）。
    msg, _ = img_run(_img_px([255] * 100), judge_band=False)
    vok("零分辨力（钳位）" in msg, f"只报不判档下钳位仍须红：{msg[:80]!r}")
    # 黑侧的射程（与白侧**故意**不对称，理由逐条写在 regress.clamp_state 的实测块里）：
    # 交付帧档全黑必须红，非交付档必须**出声但不红**——把 judge_black 的接线改成恒 True 会
    # 误杀 `just ssr-target`（靶的负对照要求全黑）与 gbuf 直读 2/4 通道，改成恒 False 会
    # 放过交付帧黑屏。两条各钉一边，缺一条就是给"顺手统一"留口子。
    msg, out = img_run(_img_px([0] * 100), judge_band=False)
    vok(not msg and any("只出声不判" in ln for ln in out),
        f"非交付档的全黑应出声不红：msg={msg[:60]!r} out={out[-1][:60]!r}")
    # FSR 档的例外：黑侧显式判红，但带不跟着判（judge_black 与 judge_band 是两根线）。
    # 缺这条，把 `judge_black` 接线删掉/改成恒 False 时，`--aa fsr` 的黑图会重新静默。
    msg, out = img_run(_img_px([0] * 100), judge_band=False, judge_black=True)
    vok("零分辨力（钳位）" in msg and "纯黑 100.000%" in msg,
        f"FSR 档全黑必须红在钳位：{msg[:80]!r}")
    vok(not any(ln.startswith("曝光带出界") for ln in out),
        f"judge_black 不该顺手打开曝光带：{out[-1][:80]!r}")
    # 近白不钳（边界语义与 regress 侧同源，这里再钉一次接线而不是只钉算子）
    msg, _ = img_run(_img_px([254] * 100), judge_band=False)
    vok(not msg, f"全 254 不该算钳位（只报不判档）：{msg[:80]!r}")

    # 曝光带的**实测读数**（期望值出处 = 2026-10-27 实机两臂，不抄被测码）
    bad, note = band_verdict(55.7, 231.1)
    vok(not bad, f"出厂交付读数应落带内：{note!r}")
    bad, note = band_verdict(94.9, 244.2)
    vok(bad and "p50 94.9" in note and "p95" not in note,
        f"×2 灵敏度臂（实测 p50 94.9）必须红、且只红在 p50 半边：{note!r}")
    # 四条边各钉一次：只测上界的话，把下界改成 0、把 p95 上界改成 255 都没人红
    for p50, p95, want in ((39.0, 231.1, "p50"), (76.0, 231.1, "p50"),
                           (55.7, 179.0, "p95"), (55.7, 251.0, "p95")):
        bad, note = band_verdict(p50, p95)
        vok(bad and note.startswith(want), f"带边界 p50={p50} p95={p95} 应红在 {want}：{note!r}")
    # 端到端（走 image_verdict 而不是只走 band_verdict）：×2 臂形态在判定时红、只报时不红
    msg, _ = img_run(_split(95, 244), judge_band=True)
    vok("曝光带出界" in msg and "p50 95.0" in msg, f"×2 臂形态应红在曝光带：{msg[:80]!r}")
    msg, _ = img_run(_split(95, 244), judge_band=False)
    vok(not msg, f"只报不判档不该红（把 judge_band 这个开关丢掉要红在这里）：{msg[:80]!r}")

    # band_mode：出厂交付档自动判 / 带覆盖只报（并点名是哪条覆盖）/ --band 强制判
    vok(band_mode() == (True, "默认交付档 ⟹ 自动判定"), f"无覆盖必须自动判：{band_mode()}")
    judge, note = band_mode(overrides=["scene:exposure=2.0"])
    vok(not judge and "只报不判" in note and "scene:exposure=2.0" in note,
        f"--set 覆盖须降级为只报不判**且点名是哪条**：{judge} {note!r}")
    judge, note = band_mode(overrides=["scene:exposure=2.0"], force=True)
    vok(judge and "强制判定" in note, f"--band 必须压过覆盖继续判：{judge} {note!r}")
    for kw in ({"from_build": True}, {"config_base": "qa/configs/ssr_rig"}, {"aa": "taa"},
               {"ssr": True}, {"render_scale": 0.5}, {"clip": 13},
               {"fsr_temporal": True}, {"fsr_jitter": True},
               # gbuf 两枚：**0 号通道必须在列**——写成 `if gbuf:` 时 gbuf=3 照样绿、
               # 只有 gbuf=0 会红（实测 `--gbuf 3` 的纯黑 65.7% 是设计态，见 band_mode 注释）。
               {"gbuf": 3}, {"gbuf": 0}):
        judge, note = band_mode(**kw)
        vok(not judge and "只报不判" in note, f"带覆盖 {kw} 应只报不判：{judge} {note!r}")
    vok("gbuf=0" in band_mode(gbuf=0)[1],
        f"gbuf=0 必须点名（漏掉 0 号通道 = `--gbuf 0` 每次误杀在钳位）：{band_mode(gbuf=0)[1]!r}")
    # 🔴 `--size` **不算覆盖**（分位数对同一场景同一机位换分辨率不敏感，见 band_mode 注释）：
    #    把它算进去 = 每次 `--size` 都自动降级成只报不判 = 这条判据最省事的静默绕法。
    vok("size" not in band_mode.__code__.co_varnames,
        "--size 不许进 band_mode 的入参（算覆盖 = 给判据开静默豁免的口）")
    done.append("出图像素自检：钳位（全白/全黑/92% 案发档响、全 254 不响、只报不判档照样响）"
                "+ 曝光带（出厂读数绿、×2 灵敏度臂 94.9 红、四条边各一条）+ band_mode 三态逐条钉住")

    if not quiet:
        print(f"[smoke] 自检 {len(done)} 项通过（patch_lua 单行子表/多行块/两条护栏 + "
              "判据段 verdicts 逐条会红 + 陈旧产物检查三态与反向用例 + 出图像素自检"
              "钳位/曝光带）")
    return done


if __name__ == "__main__":
    sys.exit(main())
