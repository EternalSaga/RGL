#!/usr/bin/env python3
"""fsr_own_oracle_check —— 阶段 3 切片 1 的 **A0 结构面对拍** 编排（stdlib-only）。

做三件事（判据本体 = `fsr_own_dump` 数据单源 + `imgqa fsr-oracle --structure-only`）：
  1. 构建/运行 dev-only 夹具 `fsr_own_dump`，产出与阶段 2 vendor 同 schema 的 manifest + 占位 raw
     （内容附件逐条 `tier: UNVERIFIED` + `unverified: true`，不参与 A1/B 判据）。
  2. 对 **vendor fp32 非 LUT 参考表** `build/fsr_oracle_fp32/dev*/spatial_static/run1`
     （`just fsr-oracle-fp32` 采集；三者排列都由 dev-only 覆盖固定为 useLut=false/fp16=false）
     跑 `imgqa fsr-oracle --structure-only`，要求 **A0 结构面全 PASS**（dev0 硬判据，其余设备
     若存在也逐份验；参考 manifest 必须确认确实是 fp32 非 LUT 排列）。
  3. 反向锚（副本上做）：改 `clearValueBits` / 资源 `mipCount` / 常量位 / 输入 sha /
     **给 accumulate_sharpen 错挂 LANCZOS_LUT** 任一 → `--structure-only` 必须 FAIL
     （rc=1 且点名 `A0 结构面不等`）；默认模式（不带 `--structure-only`）对占位内容必须 FAIL
     （不得伪造 A1/B 通过）。

退出码 = 0 仅当参考表 A0 结构面全 PASS 且全部反向锚成立。
"""
from __future__ import annotations

import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DUMP = ROOT / "build" / "tools" / "fsr_own_dump"
IMGQA = ROOT / "build" / "tools" / "imgqa" / "imgqa"
OUT = ROOT / "build" / "fsr_oracle_own"
AUX = ROOT / "build" / "fsr_oracle_own_aux"
VENDOR = ROOT / "build" / "fsr_oracle_fp32"


def run(cmd: list[str]) -> tuple[int, str]:
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    out = (p.stdout or "") + (p.stderr or "")
    print(f"$ {' '.join(str(c) for c in cmd)}")
    print(f"  rc={p.returncode}")
    return p.returncode, out


def imgqa(ref: Path, cand: Path, structure_only: bool) -> tuple[int, str]:
    cmd = [str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(cand)]
    if structure_only:
        cmd.append("--structure-only")
    return run(cmd)


def check_reference_is_fp32_nonlut(ref: Path) -> None:
    m = json.loads((ref / "manifest.json").read_text())
    perm = m["permutation"]
    if perm.get("useLut") is not False or perm.get("fp16") is not False:
        raise SystemExit(f"参考表不是 fp32 非 LUT 排列：{ref} "
                         f"useLut={perm.get('useLut')} fp16={perm.get('fp16')}")
    if m.get("capsOverride") != "fp32-nonlut":
        raise SystemExit(f"参考表 capsOverride={m.get('capsOverride')!r}，期望 'fp32-nonlut'：{ref}")
    acc = next((p for p in m["passes"] if p["label"] == "accumulate_sharpen"), None)
    if acc is None or len(acc["srv"]) != 7:
        raise SystemExit(f"参考表 accumulate_sharpen srv 应为 7 项（无 LUT）：{ref}")


def main() -> int:
    if not DUMP.is_file() or not IMGQA.is_file():
        raise SystemExit("先构建 fsr_own_dump 与 imgqa（just fsr-own-oracle 会做）")

    if OUT.exists():
        shutil.rmtree(OUT)
    cand = OUT / "spatial_static"
    rc, out = run([str(DUMP), "--out", str(cand)])
    if rc != 0:
        print(out[-3000:])
        raise SystemExit("fsr_own_dump 运行失败")

    refs = sorted(VENDOR.glob("dev*/spatial_static/run1"))
    if not refs:
        raise SystemExit("缺少 fp32 非 LUT 参考表（先跑 just fsr-oracle-fp32）："
                         "build/fsr_oracle_fp32/dev*/spatial_static/run1")
    dev0 = next((r for r in refs if r.parts[-3].startswith("dev0_")), None)
    if dev0 is None:
        raise SystemExit("缺少 dev0 的 fp32 非 LUT 参考表（验收硬判据 = dev0）")
    for r in refs:
        check_reference_is_fp32_nonlut(r)
        rc, out = imgqa(r, cand, True)
        if rc != 0 or "PASS [A0] manifest-structure" not in out:
            print(out[-4000:])
            raise SystemExit(f"{r.parts[-3]} A0 结构面对拍 FAIL：{r}")
        print(f"  {r.parts[-3]} A0 结构面 PASS：{r}")

    # 默认模式必须 FAIL（占位内容不得伪造 A1/B 通过；先绕过设备不一致可见性 ⇒ 仅断言 rc!=0）
    rc_def, out_def = imgqa(dev0, cand, False)
    if rc_def == 0:
        raise SystemExit("默认模式对占位内容 PASS —— 不得伪造 A1/B 通过")
    print("  默认模式对占位内容 FAIL（符合：tier=UNVERIFIED 不参与 A1/B）")

    # 反向锚（副本）
    if AUX.exists():
        shutil.rmtree(AUX)
    AUX.mkdir(parents=True)

    def anchor(name: str, mutate) -> None:
        d = AUX / name
        shutil.copytree(cand, d)
        mp = d / "manifest.json"
        m = json.loads(mp.read_text())
        mutate(m)
        mp.write_text(json.dumps(m, ensure_ascii=False, indent=2) + "\n")
        rc_a, out_a = imgqa(dev0, d, True)
        if rc_a != 1 or "A0 结构面不等" not in out_a:
            print(out_a[-3000:])
            raise SystemExit(f"反向锚 {name} 未按预期 FAIL（rc={rc_a}）")
        print(f"  反向锚 {name} → FAIL（A0 结构面不等）✔")

    anchor("clear_value", lambda m: m["actions"][0]["clearValueBits"].__setitem__(0, "0xdeadbeef"))

    def mut_mip(m: dict) -> None:
        for r in m["resources"]:
            if r["name"] == "FSR3UPSCALER_SpdMips":
                r["mipCount"] = 7
                return
        raise SystemExit("找不到 FSR3UPSCALER_SpdMips 资源行（夹具产物漂移）")

    anchor("resource_mip", mut_mip)
    anchor("constant_bit", lambda m: m["constantsBits"].__setitem__("tanHalfFOV", "0xdeadbeef"))
    anchor("input_sha", lambda m: m["inputs"][0].__setitem__("sha256", "0" * 64))

    def mut_lut_binding(m: dict) -> None:
        for p in m["passes"]:
            if p["label"] == "accumulate_sharpen":
                p["srv"].append({"slot": len(p["srv"]), "resourceId": 16,
                                 "resource": "LANCZOS_LUT"})
                return
        raise SystemExit("找不到 accumulate_sharpen pass（夹具产物漂移）")

    anchor("lut_binding", mut_lut_binding)
    print(f"FSR-own A0 结构面验收通过（{len(refs)} 份 fp32 非 LUT 参考表 PASS + 反向锚 5/5）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
