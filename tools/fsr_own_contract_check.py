#!/usr/bin/env python3
"""fsr_own_contract_check —— 阶段 3 小步 K 自家输入契约探针验收编排（stdlib-only）。

做四件事（判据本体 = `fsr_own_contract` 夹具的四条契约 + VVL 计数；本脚本只编排/复核，
不重写判据）：
  1. 正跑两次 `fsr_own_contract --out build/fsr_own_contract/run{1,2}`：
       · rc=0，4 条契约逐条 OK（mv 3 条 / jitter 5 条 / depth 4 条 / depthFmt 4 条）；
       · `VVL messages: 0 total, 0 unexpected`、`known entries: 0`、validation=ON；
       · 两跑 stdout 与 result.log 逐字节一致（确定性自检）。
  2. 反向锚（同一夹具 `--anchor`，期望对应判据 FAIL、rc=1）：
       · mv-expect-upscale / mv-expect-flip / mv-input-negate → probe mv FAIL；
       · jitter-expect-flip / jitter-expect-upscale → probe jitter FAIL；
       · depth-target-swap → probe depth + depthFmt FAIL；
       · depthfmt-expect-flip → probe depth 仍 OK、probe depthFmt FAIL（两条独立）；
       · vvl → 注入 VVL 报错，`unexpected > 0` 必须把 rc 打红（不被吞成 0）。
  3. 错误路径：`--shader-dir` 指向空目录（目标 SPV 缺失）→ rc!=0 且点名「读不到 SPV」。
  4. 自家 shader 变异验红（**只编到 build/fsr_own_contract/mutations 临时目录，不碰生产
     generated_shaders**）：用同一份 SLANG_FLAGS（从 shader_recipes.tsv #COMMON 读）编 4 个
     篡改副本，跑夹具必须 rc=1 且点名对应契约 FAIL：
       · 去 `* push.motionVectorScale`（scale 语义坏）→ mv FAIL；
       · 当前帧 jitter 符号 `+`→`-`（符号坏）→ jitter FAIL；
       · 当前帧 jitter 分母 renderSize→2×renderSize（等价错用上屏尺寸分母）→ jitter FAIL；
       · 9 邻域比较 `<`→`>`（深度最近方向坏）→ depth/depthFmt FAIL。
     并核对生产 generated_shaders 的两枚 SPV SHA 前后不变。

退出码 = 0 仅当正跑 4 条契约 + VVL + 两跑确定性 + 全部反锚/变异/错误路径成立。
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FIXTURE = ROOT / "build" / "tools" / "fsr_own_contract"
OUT = ROOT / "build" / "fsr_own_contract"
SHADER_DIR = ROOT / "build" / "kdx" / "generated_shaders"
KDX_SHADERS = ROOT / "kdx" / "shaders"
RECIPES = SHADER_DIR / "shader_recipes.tsv"


def run(cmd: list[str]) -> tuple[int, str]:
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    out = (p.stdout or "") + (p.stderr or "")
    print(f"$ {' '.join(str(c) for c in cmd)}")
    print(f"  rc={p.returncode}")
    return p.returncode, out


def lines_with(text: str, needle: str) -> list[str]:
    return [ln for ln in text.splitlines() if needle in ln]


def fail(msg: str) -> None:
    print(f"[fsr-own-contract-check] ERROR: {msg}", file=sys.stderr)
    raise SystemExit(1)


def find_slangc() -> Path:
    cand = ROOT / "build" / "_deps" / "slang-prebuilt-src" / "bin" / "slangc"
    if cand.exists():
        return cand
    if os.environ.get("SLANGC_DIR"):
        q = Path(os.environ["SLANGC_DIR"]) / "slangc"
        if q.exists():
            return q
    found = shutil.which("slangc")
    if found:
        return Path(found)
    fail("找不到 slangc（先 just config）")
    raise AssertionError


def read_slang_flags() -> list[str]:
    if not RECIPES.exists():
        fail(f"缺 {RECIPES}（先 just config / just build）")
    for line in RECIPES.read_text().splitlines():
        if line.startswith("#COMMON\t"):
            flags = line.split("\t", 1)[1].strip().split()
            if flags:
                return flags
    fail("shader_recipes.tsv 缺 #COMMON 行")
    raise AssertionError


def check_positive_run(out: str) -> None:
    required = {
        "probe mv:": 3,
        "probe jitter:": 5,
        "probe depth:": 4,
        "probe depthFmt(D32_SFLOAT):": 4,
    }
    for key, want in required.items():
        rows = lines_with(out, key)
        if len(rows) != want:
            fail(f"正跑读数行数不符 {key}: {len(rows)} != {want}")
        if any("**FAIL**" in r for r in rows):
            fail(f"正跑出现 **FAIL**: {key}")
    for marker in (
        "validation layer: ON",
        "VVL messages: 0 total, 0 unexpected",
        "known entries: 0",
        "[own-contract] PASS",
    ):
        if marker not in out:
            fail(f"正跑缺标记: {marker}")


def run_anchor(name: str, out_dir: Path) -> str:
    rc, out = run([str(FIXTURE), "--anchor", name, "--out", str(out_dir)])
    (OUT / f"anchor_{name}.log").write_text(out)
    if rc != 1:
        fail(f"反锚 {name}: 期望 rc=1，实得 rc={rc}")
    return out


def main() -> int:
    if not FIXTURE.is_file():
        fail("先构建 fsr_own_contract（just fsr-smoke 会做）")
    if OUT.exists():
        shutil.rmtree(OUT)
    OUT.mkdir(parents=True)

    # ── 1) 正跑两次 + 确定性 ────────────────────────────────────────────────
    run_outputs: list[str] = []
    result_logs: list[bytes] = []
    for i in (1, 2):
        d = OUT / f"run{i}"
        rc, out = run([str(FIXTURE), "--out", str(d)])
        (OUT / f"run{i}.stdout.log").write_text(out)
        if rc != 0:
            print(out[-4000:])
            fail(f"正跑 run{i} rc={rc}")
        check_positive_run(out)
        run_outputs.append(out)
        result_logs.append((d / "result.log").read_bytes())
    if run_outputs[0] != run_outputs[1]:
        fail("两跑 stdout 不一致（确定性自检失败）")
    if result_logs[0] != result_logs[1]:
        fail("两跑 result.log 不一致（确定性自检失败）")
    print("  正跑 4 条契约 OK ×2；两跑 stdout/result.log 逐字节一致 ✔")

    # ── 2) 反向锚（期望/靶篡改 + VVL 异常）────────────────────────────────
    anchors: dict[str, bool] = {}
    for name, probe_prefix, expect_fail in (
        ("mv-expect-upscale", "probe mv:", True),
        ("mv-expect-flip", "probe mv:", True),
        ("mv-input-negate", "probe mv:", True),
        ("jitter-expect-flip", "probe jitter:", True),
        ("jitter-expect-upscale", "probe jitter:", True),
        ("depth-target-swap", "probe depth:", True),
        ("depthfmt-expect-flip", "probe depthFmt(D32_SFLOAT):", True),
    ):
        out = run_anchor(name, OUT / f"anchor_{name}")
        rows = lines_with(out, probe_prefix)
        hit_fail = any("**FAIL**" in r for r in rows)
        if expect_fail and not hit_fail:
            print(out[-3000:])
            fail(f"反锚 {name}: {probe_prefix} 未出现 **FAIL**")
        if name == "depthfmt-expect-flip":
            depth_rows = lines_with(out, "probe depth:")
            if not depth_rows or any("**FAIL**" in r for r in depth_rows):
                fail("反锚 depthfmt-expect-flip 不应影响 R32 颜色深度探针（独立性）")
        anchors[name] = True
        print(f"  反锚 {name} → {probe_prefix} FAIL ✔")

    # VVL 异常不被吞成 0 unexpected
    out = run_anchor("vvl", OUT / "anchor_vvl")
    m = re.search(r"VVL messages: (\d+) total, (\d+) unexpected", out)
    if not m or int(m.group(2)) <= 0 or "VVL 白名单外报错" not in out:
        print(out[-3000:])
        fail("反锚 vvl: 未把 VVL unexpected 打红")
    anchors["vvl"] = True
    print(f"  反锚 vvl → VVL total={m.group(1)} unexpected={m.group(2)} rc=1 ✔")

    # ── 3) 错误路径：目标 SPV 缺失不被吞 ───────────────────────────────────
    empty_dir = OUT / "missing_shader"
    empty_dir.mkdir()
    rc, out = run([str(FIXTURE), "--shader-dir", str(empty_dir),
                   "--out", str(OUT / "anchor_missing_shader")])
    (OUT / "anchor_missing_shader.log").write_text(out)
    if rc == 0 or "读不到 SPV" not in out:
        print(out[-3000:])
        fail("错误路径 missing_shader: rc 应为非 0 且点名「读不到 SPV」")
    anchors["missing_spv_target"] = True
    print(f"  反锚 missing-shader-target → rc={rc} + 「读不到 SPV」✔")

    # ── 4) 自家 shader 变异验红（临时目录编译，不碰生产生成物）────────────
    slangc = find_slangc()
    flags = read_slang_flags()
    prod_spv = {
        "upscale_prepare_inputs.comp.spv":
            SHADER_DIR / "upscale_prepare_inputs.comp.spv",
        "upscale_luma_instability.comp.spv":
            SHADER_DIR / "upscale_luma_instability.comp.spv",
    }
    prod_sha_before = {k: hashlib.sha256(p.read_bytes()).hexdigest()
                       for k, p in prod_spv.items()}
    prod_src = {
        "upscale_prepare_inputs.comp.slang":
            KDX_SHADERS / "upscale_prepare_inputs.comp.slang",
        "upscale_luma_instability.comp.slang":
            KDX_SHADERS / "upscale_luma_instability.comp.slang",
    }
    prod_src_before = {k: hashlib.sha256(p.read_bytes()).hexdigest()
                       for k, p in prod_src.items()}

    mutations = [
        ("mv_scale_drop", "upscale_prepare_inputs.comp.slang",
         "return srcMotionVector * push.motionVectorScale;",
         "return srcMotionVector;",
         "probe mv:"),
        ("jitter_sign_flip", "upscale_luma_instability.comp.slang",
         "= uv + push.jitterOffset / float2(push.renderSize);",
         "= uv - push.jitterOffset / float2(push.renderSize);",
         "probe jitter:"),
        ("jitter_denom_upscale", "upscale_luma_instability.comp.slang",
         "= uv + push.jitterOffset / float2(push.renderSize);",
         "= uv + push.jitterOffset / (float2(push.renderSize) * 2.0);",
         "probe jitter:"),
        ("depth_compare_flip", "upscale_prepare_inputs.comp.slang",
         "if (nearestDepth < extents.nearest)",
         "if (nearestDepth > extents.nearest)",
         "probe depth:"),
    ]
    mut_results: dict[str, dict] = {}
    for name, shader_file, needle, replacement, probe_prefix in mutations:
        mut_root = OUT / "mutations" / name
        src_dir = mut_root / "src"
        spv_dir = mut_root / "spv"
        src_dir.mkdir(parents=True)
        spv_dir.mkdir(parents=True)
        for src in sorted(KDX_SHADERS.glob("upscale_*.slang")):
            shutil.copy2(src, src_dir / src.name)
        for spv in sorted(SHADER_DIR.glob("upscale_*.comp.spv")):
            shutil.copy2(spv, spv_dir / spv.name)
        target_src = src_dir / shader_file
        text = target_src.read_text()
        if needle not in text:
            fail(f"变异 {name}: 找不到注入点 in {shader_file}")
        target_src.write_text(text.replace(needle, replacement, 1))
        out_spv = spv_dir / shader_file.replace(".slang", ".spv")
        cmd = [str(slangc), str(target_src), *flags, "-I", str(src_dir),
               "-o", str(out_spv)]
        rc_c, out_c = run(cmd)
        (mut_root / "compile.log").write_text(out_c)
        if rc_c != 0:
            print(out_c[-3000:])
            fail(f"变异 {name}: slangc 编译失败 rc={rc_c}")
        rc_f, out_f = run([str(FIXTURE), "--shader-dir", str(spv_dir),
                           "--out", str(mut_root / "run")])
        (mut_root / "fixture.log").write_text(out_f)
        rows = lines_with(out_f, probe_prefix)
        hit_fail = any("**FAIL**" in r for r in rows)
        if rc_f != 1 or not hit_fail:
            print(out_f[-4000:])
            fail(f"变异 {name}: 未把 {probe_prefix} 打红（rc={rc_f} hit={hit_fail}）")
        mut_results[name] = {
            "shader": shader_file,
            "probe": probe_prefix,
            "fixtureRc": rc_f,
            "detected": True,
            "compileLog": str((mut_root / "compile.log").relative_to(ROOT)),
            "fixtureLog": str((mut_root / "fixture.log").relative_to(ROOT)),
        }
        print(f"  shader 变异 {name}（{shader_file}）→ {probe_prefix} FAIL ✔")

    prod_sha_after = {k: hashlib.sha256(p.read_bytes()).hexdigest()
                      for k, p in prod_spv.items()}
    prod_src_after = {k: hashlib.sha256(p.read_bytes()).hexdigest()
                      for k, p in prod_src.items()}
    if prod_sha_before != prod_sha_after:
        fail("变异编译污染了生产 generated_shaders SPV")
    if prod_src_before != prod_src_after:
        fail("变异编译污染了 kdx/shaders 源文件")

    summary = {
        "probes": {"mv": 3, "jitter": 5, "depth": 4, "depthFmt": 4},
        "vvl": {"total": 0, "unexpected": 0, "whitelistEntries": 0},
        "determinism": {"twoRunsBitwiseEqual": True},
        "anchors": anchors,
        "mutations": mut_results,
        "productionSpvUnchanged": True,
        "productionShaderSrcUnchanged": True,
        "logs": {
            "run1": str((OUT / "run1.stdout.log").relative_to(ROOT)),
            "run2": str((OUT / "run2.stdout.log").relative_to(ROOT)),
            "run1Result": str((OUT / "run1" / "result.log").relative_to(ROOT)),
            "run2Result": str((OUT / "run2" / "result.log").relative_to(ROOT)),
        },
    }
    (OUT / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n")
    total_anchors = len(anchors) + len(mut_results)
    print(f"FSR-own 输入契约探针通过：4 条契约 + VVL 0/0 + 两跑确定性 + "
          f"反锚/变异 {total_anchors}/{total_anchors}；summary = "
          f"build/fsr_own_contract/summary.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
