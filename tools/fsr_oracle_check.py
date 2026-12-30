#!/usr/bin/env python3
"""fsr-oracle 验收编排（阶段 2，docs/FSR纳入自身_plan.md §4.2）。

只做三件事（stdlib-only；量具本体在 `fsr_oracle` 夹具与 `imgqa fsr-oracle`，本脚本不重写判据）：
  1. 在本机**所有可用 Vulkan 设备**上跑 A1 档三套场景（夹具自己做两跑逐位比较），并逐设备/场景
     用 `imgqa fsr-oracle` 复核 run1↔run2 为 PASS；同时核对 manifest 的 sha256 与落盘字节一致。
  2. 跑 A0 / B 两个 policy 变体（空间静态场景）：A0 两跑 PASS；B 缺预算 **必须 FAIL**。
  3. 反向锚（都在 `build/fsr_oracle_aux/selftest` 的副本上做，不碰主产物）：
     A1 raw 改 1 字节 → FAIL；A0 结构面改一枚 clearValueBits → FAIL；
     B 档预算为 null → FAIL（且报文点名「未声明预算」）；B 档显式预算且数据相同 → PASS。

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
OUT = ROOT / "build" / "fsr_oracle"
AUX = ROOT / "build" / "fsr_oracle_aux"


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


def main() -> int:
    if not FSR_ORACLE.is_file() or not IMGQA.is_file():
        raise SystemExit("先构建 fsr_oracle 与 imgqa（just fsr-oracle 会做）")

    # ── 1. 主采集：所有设备 × 全部场景，A1 档 ─────────────────────────────────────
    if OUT.exists():
        shutil.rmtree(OUT)
    fsr_oracle("--out", str(OUT), "--policy", "a1")
    devices = json.loads((OUT / "devices.json").read_text())
    if len(devices) < 1:
        raise SystemExit("devices.json 为空：没有采到任何设备")
    print(f"采集设备数 = {len(devices)}")
    checked_pairs = 0
    for dev in devices:
        dev_root = ROOT / dev["path"] if not Path(dev["path"]).is_absolute() else Path(dev["path"])
        for scn in dev["scenarios"]:
            run1 = dev_root / scn["scenario"] / "run1"
            run2 = dev_root / scn["scenario"] / "run2"
            verify_sha(run1)
            imgqa(run1, run2, expect=0)
            checked_pairs += 1
        print(f"  device {dev['device']}: useLut={dev['useLut']} fp16={dev['fp16']} "
              f"wave={dev['waveLaneMin']}/{dev['waveLaneMax']}")
    print(f"  已核对 {checked_pairs} 组 run1↔run2（设备×场景）")

    # ── 2. 三个 policy 变体（A0 / B），空间静态场景、第一台设备 ─────────────────
    if AUX.exists():
        shutil.rmtree(AUX)
    AUX.mkdir(parents=True)
    a0_root = AUX / "policy_a0"
    b_root = AUX / "policy_b"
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
    sel = AUX / "selftest"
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

    print("FSR oracle 全部验收通过：主产物 = build/fsr_oracle（devices.json + "
          "<device>/<scenario>/run{1,2}/）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
