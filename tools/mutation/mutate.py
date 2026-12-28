#!/usr/bin/env python3
"""mutate.py —— 变异循环（备份 → 改一处 → 只编插件 → 跑宿主 → 记账 → 还原 → 复跑基线）。

跑法（两条等价，第一条是正路）：
    just mutation                       # 9 条示例变异整轮
    just mutation -- --only M6 --repeat 3
    python3 tools/mutation/mutate.py --build-dir build

设计成"读数只能是跑出来的"，每轮都做四件事：
  ① 用文件拷贝备份、拷贝还原（**不保留 mtime**，还完再 touch）——skill kdx-test-discipline
     「陈旧二进制」①；**禁用 git checkout**（会把同批未提交实现一起冲掉）。
  ② 构建返回码单独取（subprocess.returncode，不经管道）——同纪律 ③。
  ③ 跑宿主时传**当场重算**的构建签名：源码改过而 .so 没重编 → 宿主退出码 200。
  ④ 每轮还原后立刻重编 + 重跑基线，基线不是"0 红"就整轮作废（INTEGRITY-FAIL，退出码 1）。

两道"不许假绿"的自检（`--guards`，默认开，写进台账）：
  · 传一个错的签名 → 必须 rc=200（证明签名检查真的在拦，而不是恰好没触发）
  · 插件路径不存在 → 必须 rc=205（证明"根本没加载成功"不会被读成全绿）

台账 = TSV，默认落 `<build>/tools/mutation/mutation_ledger.tsv`（build 里，不脏源树）；
列里带 build_ms / host_ms ⟹ 计时读数与红绿读数同一份文件，不用跨日志拼。
"""
import argparse
import datetime
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, os.pardir, os.pardir))
sys.path.insert(0, HERE)  # 同目录模块（签名算法的唯一实现，此处只 import 不重述）
import mut_sig  # noqa: E402

PLUGIN_SRC = os.path.join(HERE, "plugin_taa_jitter.cpp")
IFACE = os.path.join(HERE, "mut_iface.hpp")
MODULE_SRC = os.path.join(REPO, "kdx", "base", "taa_jitter.cppm")
# 🔴 顺序必须与 tools/mutation/CMakeLists.txt 里 --sources 的顺序**完全一致**，
# 否则两边算出的签名不同、宿主每轮都报 200（这条是设计上的硬约束，不是风格）。
SIG_PATHS = [PLUGIN_SRC, IFACE, MODULE_SRC]

PLUGIN_TARGET = "kdx_mutation_taa"
IS_WIN = os.name == "nt"

HALTON_F_LOOP = "result += factor * static_cast<float>(i % base);"
MIRROR_ZERO = "\tif (render_w == 0u)\n\t\treturn 16u;  // = kTaaJitterPeriod"


def mirror_span(text):
    """只取 MIRROR BEGIN/END 之间，确保镜像变异绝不落到 direct 侧（结构保证）。"""
    m = re.search(r"// === MIRROR BEGIN ===.*?// === MIRROR END ===", text, re.S)
    return m.group(0) if m else ""


def m_mirror(old, new):
    def f(text):
        span = mirror_span(text)
        n = span.count(old)
        if n != 1:
            raise SystemExit(f"变异锚点在 MIRROR 段内出现 {n} 次（需 1 次）")
        i = text.index(span)
        return text[:i] + span.replace(old, new, 1) + text[i + len(span):]
    return f


def m_module(old, new):
    def f(text):
        n = text.count(old)
        if n != 1:
            raise SystemExit(f"变异锚点在模块内出现 {n} 次（需 1 次）")
        return text.replace(old, new, 1)
    return f


# 每条 = (id, 目标文件, 说明, 替换函数, 预期红的 (列, 断言) 集合, 备注)
# 空集 = 预期全绿（等价变异 / 无操作变异）——这两类是这套件的**负面**读数，别只看红的。
# 预期集合的初版来自 spike 的实测读数（mut_boost_spike/FINAL.log，2026-11-15 run7），
# 其中 M2 的初版预期是 {A1,A2}，实测 A3 也红 ⟹ 已按读数改预期并在备注留痕。
MUTATIONS = [
    ("M1-mirror-halton-mod2div", PLUGIN_SRC, "镜像 halton：i%base → i/base（经典笔误）",
     m_mirror(HALTON_F_LOOP, "result += factor * static_cast<float>(i / base);"),
     {("mirror", "A1"), ("mirror", "A2"), ("mirror", "A3")}, "只该红在 mirror 列"),
    ("M2-mirror-factor-sq", PLUGIN_SRC, "镜像 halton：初值 factor 少乘一档",
     m_mirror("float factor = 1.0f / static_cast<float>(base);",
              "float factor = 1.0f / static_cast<float>(base * base);"),
     {("mirror", "A1"), ("mirror", "A2"), ("mirror", "A3")},
     "首版预期写成 {A1,A2}，实测 A3 也红（差跳出 float 末位量级）→ 已按**读数**改预期"),
    ("M3-mirror-fsr-noguard", PLUGIN_SRC, "镜像 fsr：删掉除零护栏",
     m_mirror(MIRROR_ZERO, "\tif (false)\n\t\treturn 16u;  // = kTaaJitterPeriod"),
     {("mirror", "A5")}, "反向用例独红；A4 不动"),
    ("M4-mirror-jump-thresh", PLUGIN_SRC, "镜像跳切：位移阈 0.25r → 0.75r",
     m_mirror("if (move > 0.25f * radius)", "if (move > 0.75f * radius)"),
     {("mirror", "A6")}, "阈值两侧各一条断言才拦得住"),
    ("M5-mirror-cosmetic", PLUGIN_SRC, "镜像：无操作改写（0.0f → {0.0f}）",
     m_mirror("float result = 0.0f;", "float result{0.0f};"),
     set(), "对照组：证明这套件不是'改了就红'"),
    ("M6-module-halton-mod2div", MODULE_SRC, "模块 haltonSequence：i%base → i/base",
     m_module(HALTON_F_LOOP, "result += factor * static_cast<float>(i / base);"),
     {("direct", "A1"), ("direct", "A2"), ("direct", "A3")}, "只该红在 direct 列"),
    ("M7-module-pow2mul", MODULE_SRC, "模块 fsr：pow(n,2) → n*n",
     m_module("8.0f * std::pow(n, 2.0f)", "8.0f * n * n"),
     set(), "预期等价变异（本断言集在这五档上分不开）→ 读数说话"),
    ("M8-module-jump-thresh", MODULE_SRC, "模块 cameraJumps：位移阈 0.25 → 0.75",
     m_module("if (move > 0.25f * sceneRadius)", "if (move > 0.75f * sceneRadius)"),
     {("direct", "A6")}, ""),
    ("M9-module-halton-double", MODULE_SRC, "模块 haltonSequence：改成 double 累加再收窄",
     m_module(
         "\tfloat result = 0.0f;\n\tfloat factor = 1.0f / static_cast<float>(base);\n"
         "\tfor (uint32_t i = index; i > 0u; i /= base) {\n"
         "\t\tresult += factor * static_cast<float>(i % base);\n"
         "\t\tfactor /= static_cast<float>(base);\n\t}\n\treturn result;",
         "\tdouble result = 0.0;\n\tdouble factor = 1.0 / static_cast<double>(base);\n"
         "\tfor (uint32_t i = index; i > 0u; i /= base) {\n"
         "\t\tresult += factor * static_cast<double>(i % base);\n"
         "\t\tfactor /= static_cast<double>(base);\n\t}\n"
         "\treturn static_cast<float>(result);"),
     {("direct", "A1")}, "模块注释点名的'看着等价、实测改渲染'那条：位型锚点必须抓到"),
]

HARD = {200: "STALE-SO", 201: "ASSERT-COUNT", 202: "USAGE", 203: "ABI",
        204: "SIG-MISMATCH-COLS", 205: "LOAD-FAIL", 206: "NULL-SLOT"}


def ms(seconds):
    return int(round(seconds * 1000))


class Rig:
    """一份构建目录 = 一个可跑的工装。"""

    def __init__(self, build_dir, jobs=None):
        self.build = os.path.abspath(build_dir)
        self.jobs = jobs
        bindir = os.path.join(self.build, "tools", "mutation")
        self.host = os.path.join(bindir, "kdx_mutation" + (".exe" if IS_WIN else ""))
        self.plugin = os.path.join(bindir,
            "kdx_mutation_taa.dll" if IS_WIN else "libkdx_mutation_taa.so")
        if not os.path.isdir(self.build):
            sys.exit(f"构建目录不存在：{self.build}（先 just config）")

    def build_plugin(self):
        cmd = ["cmake", "--build", self.build, "--target", PLUGIN_TARGET]
        if self.jobs:
            cmd += ["--parallel", str(self.jobs)]
        p = subprocess.run(cmd, capture_output=True, text=True)
        if p.returncode != 0:
            tail = (p.stdout + p.stderr)[-1200:]
            print("  BUILD 输出末尾：\n" + tail)
        return p.returncode

    def sig(self):
        return mut_sig.sources_signature(SIG_PATHS)

    def run_host(self, sig=None, plugin=None):
        """返回 (退出码, 红集合, stdout)。sig=None → 用当场重算的签名。"""
        exe = plugin or self.plugin
        args = [self.host, exe, self.sig() if sig is None else sig]
        p = subprocess.run(args, capture_output=True, text=True)
        red = set()
        for line in p.stdout.splitlines():
            m = re.match(r"\s*\[RED\s*\] (A\d)\S+\s+\[(direct|mirror)", line)
            if m:
                red.add((m.group(2), m.group(1)))
        return p.returncode, red, p.stdout

    def need_binaries(self):
        missing = [p for p in (self.host, self.plugin) if not os.path.exists(p)]
        if missing:
            sys.exit("缺产物：\n    " + "\n    ".join(missing)
                     + "\n先跑一次：cmake --build %s --target kdx_mutation %s"
                       % (self.build, PLUGIN_TARGET))


class Ledger:
    HEADER = ("ts\tid\tfile\tdesc\thost_rc\tred\texpected\tverdict\tbuild_ms\thost_ms\tnote")

    def __init__(self, path):
        self.path = path
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if not os.path.exists(path):
            with open(path, "w") as f:
                f.write(self.HEADER + "\n")

    def add(self, mid, target, desc, got, red, expect, verdict, build_ms="-", host_ms="-",
            extra=""):
        ts = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        row = [ts, mid, os.path.basename(target) if target else "-", desc, str(got),
               ",".join(f"{c}:{a}" for c, a in sorted(red)) or "-",
               ",".join(f"{c}:{a}" for c, a in sorted(expect)) or "-", verdict,
               str(build_ms), str(host_ms), extra]
        with open(self.path, "a") as f:
            f.write("\t".join(row) + "\n")
        print("  " + " | ".join(row[1:]))


def write_file(path, text):
    with open(path, "w") as f:
        f.write(text)


def restore(path):
    """还原 + touch：不保留 mtime ⟹ ninja 一定认为源文件比产物新（陈旧二进制封堵）。"""
    os.replace(path + ".mutbak", path)
    os.utime(path, None)


def guards(rig, ledger):
    """两道防假绿的自检：签名检查与加载失败都必须是**硬失败**，不是红/绿。"""
    print("\n### 工装自检（护栏自己也得有阳性锚点）")
    rc, _, _ = rig.run_host(sig="0000000000000000-DEADBEEF")
    ok = rc == 200
    ledger.add("G1-guard-stale-sig", None, "传错签名必须 rc=200", rc, set(), set(),
               "OK" if ok else "GUARD-FAIL", "-", "-", "签名检查在拦" if ok else "签名不符却没硬失败")
    if not ok:
        print("  ⟹ 签名检查没生效，整套件的绿都不可信，整轮中止")
        return False
    rc, _, _ = rig.run_host(plugin=os.path.join(os.path.dirname(rig.plugin), "no_such_plugin.so"))
    ok = rc == 205
    ledger.add("G2-guard-missing-plugin", None, "插件文件缺失必须 rc=205", rc, set(), set(),
               "OK" if ok else "GUARD-FAIL", "-", "-",
               "加载失败不出绿" if ok else "缺插件却没硬失败")
    return ok


def baseline(rig, ledger, label):
    """（还原后）重编 + 重跑：必须 0 红，否则整轮作废。"""
    t0 = time.perf_counter()
    rc_build = rig.build_plugin()
    build_ms = ms(time.perf_counter() - t0)
    if rc_build != 0:
        ledger.add("BASELINE", None, label + "：还原后重建失败", "build-fail", set(), set(),
                   "INTEGRITY-FAIL", build_ms, "-", "构建返回码非 0")
        sys.exit(1)
    t0 = time.perf_counter()
    rc, red, _ = rig.run_host()
    host_ms = ms(time.perf_counter() - t0)
    if rc != 0 or red:
        ledger.add("BASELINE", None, label + "：还原后基线仍红", rc, red, set(),
                   "INTEGRITY-FAIL", build_ms, host_ms, "基线不是 0 红")
        sys.exit(1)
    print(f"  基线复绿 OK（rc={rc}，build {build_ms} ms / host {host_ms} ms）")
    return build_ms, host_ms


def check_no_stale_backup():
    """上一轮被 Ctrl-C 打断会留下 `.mutbak`（= 被测源还带着变异）。带着它跑 = 读数全废。"""
    stale = [p + ".mutbak" for p in (PLUGIN_SRC, MODULE_SRC) if os.path.exists(p + ".mutbak")]
    if stale:
        sys.exit("发现上一轮中断留下的备份，且源文件可能仍带变异：\n    " + "\n    ".join(stale)
                 + "\n处置：把备份 move 回原文件（`mv <file>.mutbak <file>`）后重跑；"
                   "确认内容是你想要的之后再来。")


def main():
    ap = argparse.ArgumentParser(description="Knodax 变异工装（Boost.DLL 插件路径）")
    ap.add_argument("--build-dir", default=os.environ.get("KDX_BUILD_DIR")
                    or os.path.join(REPO, "build"), help="CMake 构建目录（默认 <repo>/build）")
    ap.add_argument("--only", default=None, help="只跑 id 含此子串的变异")
    ap.add_argument("--repeat", type=int, default=1, help="每条重复几轮（取多把读数用）")
    ap.add_argument("--jobs", default=None, help="cmake --build --parallel 的值（抢 CPU 时压一档）")
    ap.add_argument("--ledger", default=None, help="台账路径（默认 <build>/tools/mutation/mutation_ledger.tsv）")
    ap.add_argument("--no-guards", action="store_true", help="跳过工装自检（不建议）")
    ap.add_argument("--list", action="store_true", help="列出现有变异后退出")
    ap.add_argument("--baseline", action="store_true", help="只重编 + 跑基线，不做变异")
    args = ap.parse_args([a for a in sys.argv[1:] if a != "--"])
    # 上面那行过滤是必要的：`just mutation -- --only M6` 里 just(1.58) **不吞** `--`，
    # 它会原样落进 ARGS ⟹ argparse 报 unrecognized arguments。两种写法都该能跑。

    if args.list:
        for mid, target, desc, _, expect, _ in MUTATIONS:
            print("%-28s %-24s 预期红=%s  %s" % (mid, os.path.basename(target),
                  ",".join(f"{c}:{a}" for c, a in sorted(expect)) or "-", desc))
        return 0

    rig = Rig(args.build_dir, args.jobs)
    check_no_stale_backup()
    if rig.build_plugin() != 0:
        sys.exit(1)
    rig.need_binaries()
    ledger_path = args.ledger or os.path.join(rig.build, "tools", "mutation",
                                              "mutation_ledger.tsv")
    ledger = Ledger(ledger_path)

    print(f"构建目录 {rig.build}\n宿主 {rig.host}\n插件 {rig.plugin}")
    if not args.baseline:
        if not args.no_guards and not guards(rig, ledger):
            sys.exit(1)
    base_build_ms, base_host_ms = baseline(rig, ledger, "起跑前")
    if args.baseline:
        print(f"\n台账 → {ledger_path}")
        return 0

    bad, hits = [], 0
    for mid, target, desc, repl, expect, note in MUTATIONS:
        if args.only and args.only not in mid:
            continue
        for rep in range(max(1, args.repeat)):
            tag = mid if args.repeat == 1 else f"{mid}#r{rep + 1}"
            print(f"\n### {tag}  [{os.path.basename(target)}]  {desc}")
            src = open(target).read()
            write_file(target + ".mutbak", src)          # 拷贝语义：不保留 mtime
            try:
                write_file(target, repl(src))
            except SystemExit as e:
                print(f"  MUTATE-FAILED: {e}")
                ledger.add(tag, target, desc, "-", set(), expect, "MUTATE-FAILED", "-", "-", str(e))
                restore(target)
                bad.append(tag)
                continue
            t0 = time.perf_counter()
            rc_build = rig.build_plugin()
            build_ms = ms(time.perf_counter() - t0)
            if rc_build != 0:
                print("  BUILD-FAILED（构建返回码非 0，不作红/绿读数）")
                ledger.add(tag, target, desc, "build-fail", set(), expect, "BUILD-FAILED",
                           build_ms, "-", "编译不过")
                restore(target)
                bad.append(tag)
                continue
            t0 = time.perf_counter()
            got, red, _ = rig.run_host()
            host_ms = ms(time.perf_counter() - t0)
            if got in HARD:
                ledger.add(tag, target, desc, got, red, expect, HARD[got], build_ms, host_ms,
                           "宿主硬失败：本轮不作红/绿读数")
                restore(target)
                bad.append(tag)
                baseline(rig, ledger, tag)
                continue
            verdict = "MATCH" if red == expect else "MISMATCH"
            if verdict == "MISMATCH":
                bad.append(tag)
                note = note + f" 漏={sorted(expect - red)} 多红={sorted(red - expect)}"
            if red:
                hits += 1
            ledger.add(tag, target, desc, got, red, expect, verdict, build_ms, host_ms, note)
            restore(target)
            baseline(rig, ledger, tag)

    print(f"\n=== 汇总：{len(MUTATIONS)} 条示例变异里命中 {hits} 次；异常 {len(bad)} 条 ===")
    print(f"台账 → {ledger_path}")
    if bad:
        print("异常清单：" + ", ".join(bad))
        return 1
    # 「至少一次命中」这条自检只在**所选集合里存在预期会红的变异**时才成立：
    # `--only M5` 只跑无操作变异（预期就该全绿），拿它判"判据坏了"是误报。
    selected = [m for m in MUTATIONS if not args.only or args.only in m[0]]
    should_hit = any(exp for _, _, _, _, exp, _ in selected)
    if hits == 0 and should_hit:
        print("所选变异里预期会红的一条都没红 ⟹ 判据本身可能坏了（例：插件没接上、断言集为空），"
              "不当通过")
        return 1
    if hits == 0:
        print("所选集合本来就不该红（等价/无操作变异）⟹ 不因「零命中」判失败")
    print(f"起跑前基线 build={base_build_ms} ms / host={base_host_ms} ms")
    return 0


if __name__ == "__main__":
    sys.exit(main())
