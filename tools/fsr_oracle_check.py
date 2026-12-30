#!/usr/bin/env python3
"""fsr-oracle 验收编排（阶段 2，docs/FSR纳入自身_plan.md §4.2）。

只做三件事（stdlib-only；量具本体在 `fsr_oracle` 夹具与 `imgqa fsr-oracle`，本脚本不重写判据）：
  1. 在本机**所有可用 Vulkan 设备**上跑 A1 档全部场景（五套：contract_probe / spatial_static /
     spatial_moving / temporal_smoke / temporal_multi；夹具自己做两跑逐位比较），并逐设备/场景
     用 `imgqa fsr-oracle` 复核 run1↔run2 为 PASS；同时核对 manifest 的 sha256 与落盘字节一致，
     以及 manifest/devices 的 permutation 元数据与真实 shader 绑定一致（useLut ↔ LANCZOS_LUT）。
  2. 跑 A0 / B 两个 policy 变体（空间静态场景）：A0 两跑 PASS；B 缺预算 **必须 FAIL**。
  3. 反向锚（都在 `<out>_aux/selftest` 的副本上做，不碰主产物）：
     A1 raw 改 1 字节 → FAIL；A0 结构面改一枚 clearValueBits → FAIL；
     B 档预算为 null → FAIL（且报文点名「未声明预算」）；B 档显式预算且数据相同 → PASS。

## 能力覆盖模式（阶段 3 切片 A：采自家 fp32 解析实现的参考表）
  --caps auto          （默认）真实设备能力，产物 build/fsr_oracle
  --caps fp32-nonlut   dev-only 覆盖 wave=16/32 + fp16=false（vendor 选 fp32 非 LUT 排列），
                       产物默认 build/fsr_oracle_fp32
  --caps fp32-lut      同上但 wave=32/64（fp32 + LUT），产物默认 build/fsr_oracle_fp32_lut
  --no-aux             跳过 policy 变体/反向锚（fp32 参考表采集用；run1↔run2 与元数据自检仍跑）

退出码 = 0 仅当以上每条期望都成立。
"""
from __future__ import annotations

import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FSR_ORACLE = ROOT / "build" / "third_party" / "fsr" / "fsr_oracle"
IMGQA = ROOT / "build" / "tools" / "imgqa" / "imgqa"


def run(cmd: list[str], expect: int | None = None) -> tuple[int, str]:
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    out = (p.stdout or "") + (p.stderr or "")
    print(f"$ {' '.join(str(c) for c in cmd)}")
    if p.returncode != 0 or expect is not None:
        print(out[-4000:])
    print(f"  rc={p.returncode}")
    if expect is not None and p.returncode != expect:
        raise SystemExit(f"期望 rc={expect}，实得 rc={p.returncode}：{' '.join(map(str, cmd))}")
    return p.returncode, out


def fsr_oracle(*args: str) -> None:
    run([str(FSR_ORACLE), *args])


def imgqa(ref: Path, cand: Path, expect: int, needle: str | None = None) -> str:
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(cand)],
                 expect=expect)
    if needle is not None and needle not in out:
        raise SystemExit(f"报文缺关键字 {needle!r}：\n{out[-2000:]}")
    return out


def verify_sha(run_dir: Path) -> int:
    m = json.loads((run_dir / "manifest.json").read_text())
    n = 0
    for a in m["attachments"]:
        data = (run_dir / a["file"]).read_bytes()
        got = hashlib.sha256(data).hexdigest()
        if got != a["sha256"]:
            raise SystemExit(f"manifest sha256 与落盘不符: {run_dir / a['file']}")
        n += 1
    return n


def copy_dir(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def rewrite_attachments(manifest_dir: Path, mutate) -> None:
    mp = manifest_dir / "manifest.json"
    m = json.loads(mp.read_text())
    for a in m["attachments"]:
        mutate(a)
    mp.write_text(json.dumps(m, ensure_ascii=False, indent=2) + "\n")


def parse_args(argv: list[str]) -> tuple[str, Path, bool]:
    caps = "auto"
    out: Path | None = None
    aux = True
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--caps" and i + 1 < len(argv):
            caps = argv[i + 1]
            i += 2
        elif a == "--out" and i + 1 < len(argv):
            out = Path(argv[i + 1])
            if not out.is_absolute():
                out = ROOT / out
            i += 2
        elif a == "--no-aux":
            aux = False
            i += 1
        else:
            raise SystemExit(f"未知参数: {a}")
    if caps not in ("auto", "fp32-nonlut", "fp32-lut"):
        raise SystemExit("--caps 只认 auto|fp32-nonlut|fp32-lut")
    if out is None:
        out = ROOT / "build" / (
            "fsr_oracle" if caps == "auto" else
            "fsr_oracle_fp32" if caps == "fp32-nonlut" else "fsr_oracle_fp32_lut")
    return caps, out, aux


def expected_permutation(caps: str) -> dict[str, object] | None:
    if caps == "fp32-nonlut":
        return {"useLut": False, "fp16": False, "waveLaneMin": 16, "waveLaneMax": 32}
    if caps == "fp32-lut":
        return {"useLut": True, "fp16": False, "waveLaneMin": 32, "waveLaneMax": 64}
    return None


def check_manifest_metadata(run_dir: Path, dev: dict, caps: str,
        expect_perm: dict[str, object] | None) -> None:
    """元数据自检：manifest/devices 的 permutation 与真实 shader 绑定必须一致。"""
    m = json.loads((run_dir / "manifest.json").read_text())
    perm = m["permutation"]
    if m.get("capsOverride") != caps:
        raise SystemExit(f"{run_dir}: manifest capsOverride={m.get('capsOverride')!r}，"
                         f"期望 {caps!r}")
    for key in ("useLut", "fp16", "waveLaneMin", "waveLaneMax"):
        if perm[key] != dev[key]:
            raise SystemExit(f"{run_dir}: manifest permutation.{key}={perm[key]!r} 与 "
                             f"devices.json {dev[key]!r} 不一致")
    if expect_perm is not None:
        for key, want in expect_perm.items():
            if perm[key] != want:
                raise SystemExit(f"{run_dir}: permutation.{key}={perm[key]!r}，期望 {want!r}"
                                 f"（caps={caps}）")
    # 真实排列选择：LUT 排列的 accumulate_sharpen srv 多一枚 LANCZOS_LUT。
    acc = next((p for p in m["passes"] if p["label"] == "accumulate_sharpen"), None)
    if acc is None:
        raise SystemExit(f"{run_dir}: manifest 缺 accumulate_sharpen pass")
    has_lut = any(b["resourceId"] == 16 or b["resource"] == "LANCZOS_LUT"
                  for b in acc["srv"])
    if has_lut != perm["useLut"]:
        raise SystemExit(f"{run_dir}: permutation.useLut={perm['useLut']} 与 "
                         f"accumulate_sharpen 的 LANCZOS_LUT 绑定（{has_lut}）不一致")
    if perm["useLut"] and len(acc["srv"]) != 8:
        raise SystemExit(f"{run_dir}: LUT 排列 accumulate_sharpen srv 应为 8 项，实得 {len(acc['srv'])}")
    if not perm["useLut"] and len(acc["srv"]) != 7:
        raise SystemExit(f"{run_dir}: 非 LUT 排列 accumulate_sharpen srv 应为 7 项，实得 {len(acc['srv'])}")


def main() -> int:
    caps, out, run_aux = parse_args(sys.argv[1:])
    if not FSR_ORACLE.is_file() or not IMGQA.is_file():
        raise SystemExit("先构建 fsr_oracle 与 imgqa（just fsr-oracle 会做）")
    expect_perm = expected_permutation(caps)

    # ── 1. 主采集：所有设备 × 全部场景，A1 档 ─────────────────────────────────────
    if out.exists():
        shutil.rmtree(out)
    caps_args = [] if caps == "auto" else ["--caps", caps]
    fsr_oracle("--out", str(out), "--policy", "a1", *caps_args)
    devices = json.loads((out / "devices.json").read_text())
    if len(devices) < 1:
        raise SystemExit("devices.json 为空：没有采到任何设备")
    print(f"采集设备数 = {len(devices)}（caps={caps} out={out}）")
    checked_pairs = 0
    for dev in devices:
        dev_root = ROOT / dev["path"] if not Path(dev["path"]).is_absolute() else Path(dev["path"])
        for scn in dev["scenarios"]:
            run1 = dev_root / scn["scenario"] / "run1"
            run2 = dev_root / scn["scenario"] / "run2"
            verify_sha(run1)
            imgqa(run1, run2, expect=0)
            check_manifest_metadata(run1, dev, caps, expect_perm)
            checked_pairs += 1
        print(f"  device {dev['device']}: caps={dev.get('capsOverride')} "
              f"useLut={dev['useLut']} fp16={dev['fp16']} "
              f"wave={dev['waveLaneMin']}/{dev['waveLaneMax']}")
    print(f"  已核对 {checked_pairs} 组 run1↔run2（设备×场景）+ 元数据/绑定一致性")

    if not run_aux:
        print(f"FSR oracle 采集验收通过（跳过 policy 变体/反向锚）：产物 = {out}")
        return 0

    # ── 2. 三个 policy 变体（A0 / B），空间静态场景、第一台设备 ─────────────────
    aux_root = out.parent / (out.name + "_aux")
    if aux_root.exists():
        shutil.rmtree(aux_root)
    aux_root.mkdir(parents=True)
    a0_root = aux_root / "policy_a0"
    b_root = aux_root / "policy_b"
    fsr_oracle("--out", str(a0_root), "--device", "0", "--scenario", "spatial_static",
               "--policy", "a0")
    d0 = json.loads((a0_root / "devices.json").read_text())[0]
    a0_dev = (ROOT / d0["path"]) if not Path(d0["path"]).is_absolute() else Path(d0["path"])
    a0_run1 = a0_dev / "spatial_static" / "run1"
    a0_run2 = a0_dev / "spatial_static" / "run2"
    imgqa(a0_run1, a0_run2, expect=0)

    fsr_oracle("--out", str(b_root), "--device", "0", "--scenario", "spatial_static",
               "--policy", "b")
    db = json.loads((b_root / "devices.json").read_text())[0]
    b_dev = (ROOT / db["path"]) if not Path(db["path"]).is_absolute() else Path(db["path"])
    b_run1 = b_dev / "spatial_static" / "run1"
    b_run2 = b_dev / "spatial_static" / "run2"
    # B 档策略不填预算 ⟹ 比较器必须 FAIL 且点名「未声明预算」（反向锚 1 = 缺预算）
    imgqa(b_run1, b_run2, expect=1, needle="未声明预算")

    # ── 3. 反向锚（副本上做）──────────────────────────────────────────────────────
    sel = aux_root / "selftest"
    sel.mkdir(parents=True)
    first_dev = devices[0]
    first_dir = ROOT / first_dev["path"] if not Path(first_dev["path"]).is_absolute() \
        else Path(first_dev["path"])
    src_run = first_dir / "spatial_static" / "run1"
    src_manifest = json.loads((src_run / "manifest.json").read_text())

    # 3a. A1 raw 改 1 字节 → 必须 FAIL [A1]
    copy_dir(src_run, sel / "a1_ref")
    copy_dir(src_run, sel / "a1_cand")
    a1_att = next(a for a in src_manifest["attachments"] if a["tier"] == "A1")
    raw_path = sel / "a1_cand" / a1_att["file"]
    raw = bytearray(raw_path.read_bytes())
    raw[-1] ^= 0x01
    raw_path.write_bytes(raw)
    out_a1 = imgqa(sel / "a1_ref", sel / "a1_cand", expect=1)
    if "FAIL [A1]" not in out_a1:
        raise SystemExit("A1 逐位反向锚未报 FAIL [A1]")
    print("  反向锚 A1 改 1 字节 → FAIL ✔")

    # 3b. A0 结构面：改清单一枚 clearValueBits → 必须 FAIL（manifest-structure）
    copy_dir(src_run, sel / "a0_ref")
    copy_dir(src_run, sel / "a0_cand")
    mp = sel / "a0_cand" / "manifest.json"
    m = json.loads(mp.read_text())
    m["actions"][0]["clearValueBits"][0] = "0xdeadbeef"
    mp.write_text(json.dumps(m, ensure_ascii=False, indent=2) + "\n")
    imgqa(sel / "a0_ref", sel / "a0_cand", expect=1, needle="A0 结构面不等")
    print("  反向锚 A0 结构面改 clearValueBits → FAIL ✔")

    # 3c. B 档预算为 null → FAIL（未声明预算）；B 档显式预算（数据相同）→ PASS
    copy_dir(src_run, sel / "b_ref")
    copy_dir(src_run, sel / "b_cand")
    for d in (sel / "b_ref", sel / "b_cand"):
        rewrite_attachments(d, lambda a: (a.__setitem__("tier", "B"),
                                          a.__setitem__("budget", None)))
    imgqa(sel / "b_ref", sel / "b_cand", expect=1, needle="未声明预算")
    print("  反向锚 B 档缺预算 → FAIL（未声明预算）✔")
    for d in (sel / "b_ref", sel / "b_cand"):
        rewrite_attachments(d, lambda a: a.__setitem__(
            "budget", {"maxAbs": 0.0, "maxUlp": 0, "diffPixelRatio": 0.0}))
    imgqa(sel / "b_ref", sel / "b_cand", expect=0)
    print("  反向锚 B 档显式零预算且数据相同 → PASS ✔")

    print(f"FSR oracle 全部验收通过：主产物 = {out}（devices.json + "
          "<device>/<scenario>/run{1,2}/）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
