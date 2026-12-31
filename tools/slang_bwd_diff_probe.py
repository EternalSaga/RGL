#!/usr/bin/env python3
"""slang bwd_diff 跨模块 bug 探针（dev-only，stdlib-only，常驻 `just upscale-grad-check`）。

复用 `tools/upstream/slang_bwd_diff_repro/run.py` 的三模块最小复现（repro.slang）与阳性
对照（control_wrapper.slang），按当前 slangc 版本断言：

  · 2026.16：repro 必报 BUG_PRESENT（direct=4 / indirect=0）、薄包装 control_wrapper PASS
    （FIXED）；若裸 repro 或薄包装不报 bug（比如误覆了包装/生成物漂移）→ 探针红；
  · 2026.22.1+：repro 报 FIXED（direct=indirect=4）→ 探针绿并提醒可移除薄包装
    （不把「上游修了」当失败）；若报 BUG_PRESENT → 红；
  · 其他未验证版本：只要求状态可判定（BUG_PRESENT/FIXED）且薄包装 FIXED，打印告警。

系统 slang 的 `-target cpp` 内嵌 prelude 归一化在 run.py 内完成（仅工具兼容，不进生产构建）。

退出码：0 符合期望；1 断言不符 / 编译运行失败。
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
ROOT = TOOLS_DIR.parent
RUN_PY = TOOLS_DIR / "upstream" / "slang_bwd_diff_repro" / "run.py"
SUMMARY = ROOT / "build" / "upstream_slang_bwd_diff" / "probe_summary.json"


def parse_version(text: str) -> tuple[int, ...] | None:
    m = re.search(r"(\d+)\.(\d+)(?:\.(\d+))?", text)
    if not m:
        return None
    parts = [int(m.group(1)), int(m.group(2))]
    if m.group(3) is not None:
        parts.append(int(m.group(3)))
    return tuple(parts)


def expected_status(version: tuple[int, ...] | None) -> str:
    if version is None:
        return "unknown"
    if len(version) >= 2 and version[0] == 2026 and version[1] == 16:
        return "bug"
    if version >= (2026, 22, 1):
        return "fixed"
    return "unknown"


def run_case(slangc: Path, case: str, expect: str | None) -> dict:
    cmd = [sys.executable, str(RUN_PY), "--slangc", str(slangc), "--case", case]
    if expect == "bug":
        cmd.append("--expect-bug")
    elif expect == "fixed":
        cmd.append("--expect-fixed")
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    out = (p.stdout or "") + (p.stderr or "")
    result: dict = {
        "case": case,
        "expect": expect,
        "rc": p.returncode,
        "status": "UNPARSED",
        "direct": None,
        "indirect": None,
        "version": None,
        "output": out.strip(),
    }
    for line in out.splitlines():
        if line.startswith("RESULT "):
            for token in line.split()[1:]:
                if "=" not in token:
                    continue
                key, value = token.split("=", 1)
                if key == "status":
                    result["status"] = value
                elif key == "direct":
                    result["direct"] = float(value)
                elif key == "indirect":
                    result["indirect"] = float(value)
                elif key == "version":
                    result["version"] = value
            break
    return result


def main() -> int:
    sys.path.insert(0, str(TOOLS_DIR))
    import slang_locator  # noqa: E402

    ap = argparse.ArgumentParser(description="slang bwd_diff cross-module bug probe")
    ap.add_argument("--slangc", default=None, help="slangc 路径（默认与 CMake 同优先级）")
    args = ap.parse_args()

    if args.slangc:
        slangc = Path(args.slangc).resolve()
    else:
        try:
            slangc = slang_locator.find_slangc(ROOT)
        except FileNotFoundError as exc:
            print(f"[bug-probe-ERROR] {exc}", file=sys.stderr)
            return 1
    if not slangc.is_file():
        print(f"[bug-probe-ERROR] slangc 不存在: {slangc}", file=sys.stderr)
        return 1

    ver_out = subprocess.run([str(slangc), "-version"], text=True, capture_output=True)
    ver_text = (ver_out.stdout or ver_out.stderr or "").strip().splitlines()
    version_text = ver_text[0].strip() if ver_text else "unknown"
    version = parse_version(version_text)
    expectation = expected_status(version)

    print(f"[bug-probe] slangc={slangc} version={version_text} expected_repro={expectation}",
          flush=True)

    problems: list[str] = []
    notes: list[str] = []

    # 1) 裸 repro：按版本期望（2026.16 → BUG_PRESENT；2026.22.1+ → FIXED）
    repro_expect = {"bug": "bug", "fixed": "fixed", "unknown": None}[expectation]
    repro = run_case(slangc, "repro", repro_expect)
    if repro["rc"] != 0:
        problems.append(f"repro rc={repro['rc']}（期望 rc=0，status={repro['status']}）")
    if expectation == "bug":
        if repro["status"] != "BUG_PRESENT":
            problems.append(
                f"2026.16 上 repro 必须 BUG_PRESENT（反锚：裸 repro 不报 bug 即红），"
                f"实得 status={repro['status']} direct={repro['direct']} indirect={repro['indirect']}")
        else:
            notes.append("2026.16 已知 bug 复现（direct=4 / indirect=0）→ 保留薄包装规避")
    elif expectation == "fixed":
        if repro["status"] != "FIXED":
            problems.append(
                f"{version_text} 期望 FIXED，实得 status={repro['status']} "
                f"direct={repro['direct']} indirect={repro['indirect']}")
    else:
        if repro["status"] not in ("BUG_PRESENT", "FIXED"):
            problems.append(f"未验证版本 {version_text} 上 repro 状态不可判定: {repro['status']}")
        else:
            notes.append(f"未验证版本 {version_text}：实测 status={repro['status']}（不硬断言，仅记录）")
    if repro["status"] == "FIXED" or expectation == "fixed":
        if repro["status"] == "FIXED":
            notes.append(
                "当前 slang 已修复该 bug：可移除薄包装规避（按 docs/上游投递_Slang_bwd_diff.md "
                "与 just upscale-grad-check 复核后移除；不把修复当失败）")

    # 2) 阳性对照：入口薄包装 path 必须始终 FIXED（与版本无关）
    control = run_case(slangc, "control_wrapper", "fixed")
    if control["rc"] != 0 or control["status"] != "FIXED":
        problems.append(
            f"control_wrapper 必须 FIXED（阳性对照），实得 rc={control['rc']} "
            f"status={control['status']} direct={control['direct']} indirect={control['indirect']}")

    print(
        f"[bug-probe] repro: status={repro['status']} direct={repro['direct']} "
        f"indirect={repro['indirect']} rc={repro['rc']}", flush=True)
    print(
        f"[bug-probe] control_wrapper: status={control['status']} direct={control['direct']} "
        f"indirect={control['indirect']} rc={control['rc']}", flush=True)
    for note in notes:
        print(f"[bug-probe] {note}", flush=True)
    for problem in problems:
        print(f"[bug-probe-ERROR] {problem}", file=sys.stderr, flush=True)

    ok = not problems
    SUMMARY.parent.mkdir(parents=True, exist_ok=True)
    SUMMARY.write_text(json.dumps({
        "slangc": str(slangc),
        "version": version_text,
        "expected": expectation,
        "ok": ok,
        "repro": repro,
        "controlWrapper": control,
        "notes": notes,
        "problems": problems,
    }, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"[bug-probe] {'PASS' if ok else 'FAIL'}; summary = {SUMMARY}", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
