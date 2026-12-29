#!/usr/bin/env python3
"""同一份测试二进制连跑 N 轮，要求「用例数 / 断言数」逐轮相同（只准 stdlib）。

## 这条判据防的是什么（2026-12-29 实测的两次事故形态）
`just test` 曾长期允许「同一二进制同一命令，断言总数逐次不同」（实测 426754…428129）。
两种真实成因，都**看着绿**：

1. **断言在非主线程执行**：doctest 的断言计数器不是线程安全的。`test_render_graph_concurrency`
   的写线程每轮调 `stateA()/stateB()`，而它们经 `baseRuntime()` 的 `REQUIRE(loaded.has_value())`
   做断言——每轮应记 400 条、实际只记到 240…248 条（**断言被并发写吞掉**，红不了）。
2. **断言写在"迭代次数由调度决定"的循环里**：`test_param_bridge` 的 `while (!stop)` 里每轮
   `CHECK`，条数随调度漂移 ±100，而且会把"这一轮几乎什么都没观测到"藏成绿色（假绿）。

两处修好后 3 轮恒为 426754。所以这条判据的锚是**可复现性本身**：断言数变了，说明"至少有一条
断言在某些轮里没跑或被吞"，而那正是「看起来已完工的半吊子」。

## 怎么用
    python3 tools/test_repeat.py --binary build/tests/kdx_tests --runs 2 -- --test-suite-exclude=gpu

`--` 之后的参数原样传给二进制（CWD 保持调用者的 CWD——不少用例按 CWD 找配置/产物）。

## 落在门禁里
`just test` = 本脚本 + `--runs 2`（整轮非 GPU 用例约 4 s，翻倍可忽略）。发现漂移时脚本逐行给出
两轮读数与排查配方（先按套件/用例名二分；**别用 `-s`**，逐条打印慢 ~100×）。
"""

import argparse
import subprocess
import sys

# doctest 汇总行的两种形态（有的版本会带 "| N failed"）
CASES_PREFIX = "[doctest] test cases:"
ASSERT_PREFIX = "[doctest] assertions:"

DIAGNOSIS = """
[test-repeat] 排查配方（二分到具名用例，别猜）：
  1. 先按套件/用例名排除一半，例：`kdx_tests --test-suite-exclude=gpu -tce="param_bridge*,S5b-3*"`
     再对剩下的半集连跑两轮比总数；命中半集就继续二分，直到剩一例。
  2. 🔴 **别用 `-s`**（逐条打印成功断言）：整轮从 4 s 变成 >10 min，是本次定位绕远路的主因。
  3. 找到那一例后按两种已知形态改：
     ① 断言在 `std::thread` / `std::jthread` 的 lambda 里，或它**间接调用**的 helper 里
        （helper 里的 REQUIRE 也算）——doctest 计数器不是线程安全的，断言会被吞；
        修法 = 主线程预建/预判，线程只搬数据；线程内只记 bool/计数，join 之后再断言。
     ② 断言写在"迭代次数由调度决定"的循环里——条数随调度漂移，且会掩盖"一次都没观测到"。
        修法 = 循环里只累计违例次数，join 之后一次性断言，并补"至少观测到一次"的前提守卫。
"""


def parse_counts(output: str) -> tuple[int | None, int | None]:
    """从 doctest 汇总行取 (用例数, 断言数)；取不到 = None（格式变了必须出声）。"""
    cases = asserts = None
    for line in output.splitlines():
        if line.startswith(CASES_PREFIX):
            cases = _first_int(line)
        elif line.startswith(ASSERT_PREFIX):
            asserts = _first_int(line)
    return cases, asserts


def _first_int(line: str) -> int | None:
    for token in line.split():
        token = token.strip("|,")
        if token.isdigit():
            return int(token)
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description="连跑 N 轮并要求用例数/断言数逐轮相同")
    ap.add_argument("--binary", required=True, help="测试二进制路径（相对调用者 CWD）")
    ap.add_argument("--runs", type=int, default=2, help="轮数（默认 2）")
    args, rest = ap.parse_known_args()
    passthrough = rest[1:] if rest and rest[0] == "--" else rest
    if args.runs < 2:
        print("[test-repeat] --runs 至少 2（比一轮相同等于没判据）", file=sys.stderr)
        return 2

    rounds: list[tuple[int, int | None, int | None]] = []
    first_output = ""
    for index in range(args.runs):
        proc = subprocess.run([args.binary, *passthrough], capture_output=True, text=True)
        output = proc.stdout + proc.stderr
        if index == 0:
            first_output = output
        if proc.returncode != 0:
            # 用例真的红了：把这一轮的完整输出交出去（这才是人要看的东西），别被计数判据盖住。
            print(output, end="")
            print(f"[test-repeat] 🔴 第 {index + 1} 轮退出码 {proc.returncode}"
                  f"（用例失败，不是计数漂移）", file=sys.stderr)
            return proc.returncode
        cases, asserts = parse_counts(output)
        if cases is None or asserts is None:
            print(output, end="")
            print("[test-repeat] 🔴 认不出 doctest 汇总行（格式变了？）——"
                  "本判据**未执行**，别把这条读成绿", file=sys.stderr)
            return 2
        rounds.append((index + 1, cases, asserts))

    # 第一轮输出照旧打出来（人看的就是它）；后续轮只用于比对。
    print(first_output, end="")

    baseline_cases, baseline_asserts = rounds[0][1], rounds[0][2]
    drift = [r for r in rounds[1:] if r[1] != baseline_cases or r[2] != baseline_asserts]
    if not drift:
        print(f"[test-repeat] {args.runs} 轮一致：{baseline_cases} 例 / "
              f"{baseline_asserts} 断言（口径 → tools/test_repeat.py 文件头）")
        return 0

    print("[test-repeat] 🔴 用例数/断言数不可复现：", file=sys.stderr)
    for number, cases, asserts in rounds:
        print(f"  第 {number} 轮 {cases} 例 / {asserts} 断言", file=sys.stderr)
    print(DIAGNOSIS, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
