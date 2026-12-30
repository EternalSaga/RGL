#!/usr/bin/env python3
"""fsr_own_gpu_check —— 阶段 3 小步 E/F 自家 GPU oracle 采集 + A1 对拍编排（stdlib-only）。

只做编排（判据本体 = `tools/fsr_own_oracle` 夹具 + `imgqa fsr-oracle` + 本脚本的确定性/
SHA/反向锚断言；不重写对拍判据）：
  1. 跑 dev-only GPU 夹具 `fsr_own_oracle`：同一 GPU 上用自家 shader SPV + 自家
     `upscale_types/params/tables/actions` 按 8 pass 顺序/绑定（fp32 非 LUT）执行
     `contract_probe` / `spatial_static` / `spatial_moving` 三套场景（每场景 run1/run2）。
     夹具自身已做两跑逐文件比较；本脚本再独立复核 manifest SHA ↔ 落盘 raw、run1↔run2 逐字节。
  2. 对每个设备/场景，用 `imgqa fsr-oracle` 与 `build/fsr_oracle_fp32` 的同设备同场景参考表
     对拍：
       · A0 结构面 + clear-state（真实 GPU 清值）= 硬判据；
       · `prepare_inputs` 内容附件 + 其 final 共享图 = A1 逐位硬判据；
       · `luma_pyramid` / `shading_change_pyramid` 已实现内容（离散资源 SpdAtomicCounter/
         FrameInfo/SpdMips 按 vendor policy 标 A0，FarthestDepthMip1 标 A1）= 逐位硬判据；
       · 其余 5 个未实现 pass 的内容 = `UNVERIFIED` 显式 SKIP（不计入 PASS 判据）。
  3. 反向锚（副本上做）：
       · A1 附件（prepare_inputs 与 luma_pyramid FarthestDepthMip1）改 1 字节 → FAIL [A1]；
       · A0 clear-state 改 1 字节 → FAIL [A0]；
       · A0 已实现内容（shading_change_pyramid SpdMips，全零场景仍参与判据）改 1 字节 →
         FAIL [A0]；
       · 全部附件改 UNVERIFIED → 无已验证层 ⇒ 整体 FAIL（UNVERIFIED 不得凑 PASS）；
       · 单个 UNVERIFIED 附件改字节 → 仍 SKIP、不得出现 PASS [UNVERIFIED]、rc 仍 0。

退出码 = 0 仅当全部设备/场景对拍 PASS、两跑逐字节一致、SHA 自洽且四条反向锚成立。
需真设备 + VVL；不进 `just gates`。参考表不存在时先跑 `just fsr-oracle-fp32`。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FIXTURE = ROOT / "build" / "tools" / "fsr_own_oracle"
IMGQA = ROOT / "build" / "tools" / "imgqa" / "imgqa"
OUT = ROOT / "build" / "fsr_oracle_own_gpu"
REF = ROOT / "build" / "fsr_oracle_fp32"
AUX = ROOT / "build" / "fsr_oracle_own_gpu_aux"
SCENARIOS = ("contract_probe", "spatial_static", "spatial_moving")


def run(cmd: list[str], expect: int | None = None) -> tuple[int, str]:
    p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    out = (p.stdout or "") + (p.stderr or "")
    print(f"$ {' '.join(str(c) for c in cmd)}")
    if expect is not None and p.returncode != expect:
        print(out[-4000:])
    print(f"  rc={p.returncode}")
    if expect is not None and p.returncode != expect:
        raise SystemExit(f"期望 rc={expect}，实得 rc={p.returncode}：{' '.join(map(str, cmd))}")
    return p.returncode, out


def resolve_path(p: str) -> Path:
    q = Path(p)
    return q if q.is_absolute() else (ROOT / q)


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


def compare_dirs(a: Path, b: Path) -> None:
    fa = {p.name: p for p in a.iterdir() if p.is_file()}
    fb = {p.name: p for p in b.iterdir() if p.is_file()}
    if set(fa) != set(fb):
        raise SystemExit(f"run1/run2 文件集合不同: {a} vs {b}")
    for name in sorted(fa):
        if fa[name].read_bytes() != fb[name].read_bytes():
            raise SystemExit(f"run1/run2 字节不同: {name} ({a})")


def check_own_manifest_contract(run_dir: Path, ref_dir: Path) -> None:
    m = json.loads((run_dir / "manifest.json").read_text())
    r = json.loads((ref_dir / "manifest.json").read_text())
    if m["device"]["name"] != r["device"]["name"]:
        raise SystemExit(f"device 名不一致: own={m['device']['name']!r} "
                         f"ref={r['device']['name']!r}")
    perm = m["permutation"]
    want = {"hdr": True, "lowResMotionVectors": True, "jitterCancellation": False,
            "depthInverted": False, "depthInfinite": False, "sharpen": True,
            "useLut": False, "fp16": False}
    for k, v in want.items():
        if perm.get(k) != v:
            raise SystemExit(f"own permutation.{k}={perm.get(k)!r}，期望 {v!r}：{run_dir}")
    # tier 诚实标注：clear-state A0；prepare_inputs 内容 + final 3 共享图 A1；
    # luma_pyramid/shading_change_pyramid 已实现内容按 vendor policy 分档（离散资源 A0、
    # 其余 A1）；其余 5 个未实现 pass 的内容 UNVERIFIED。
    discrete = ("SpdAtomicCounter", "FrameInfo", "SpdMips")
    implemented_passes = ("prepare_inputs", "luma_pyramid", "shading_change_pyramid")
    for a in m["attachments"]:
        p, c, t = a["pass"], a["criterion"], a["tier"]
        if c == "clear-state":
            if t != "A0":
                raise SystemExit(f"clear-state 附件应标 A0，实为 {t}: {a['name']}")
        elif p in implemented_passes:
            want = "A0" if any(k in a["resource"] for k in discrete) else "A1"
            if t != want:
                raise SystemExit(f"{p} 内容附件应标 {want}，实为 {t}: {a['name']}")
        elif p == "final" and a["resource"] != "shared.upscaling_output":
            if t != "A1":
                raise SystemExit(f"final 共享图应标 A1，实为 {t}: {a['name']}")
        else:
            if t != "UNVERIFIED":
                raise SystemExit(f"未实现 pass 内容应标 UNVERIFIED，实为 {t}: {a['name']}")


def mutate_attachment(run_dir: Path, pick, mutate_files: bool = True) -> str:
    mp = run_dir / "manifest.json"
    m = json.loads(mp.read_text())
    att = next(a for a in m["attachments"] if pick(a))
    if mutate_files:
        raw = run_dir / att["file"]
        data = bytearray(raw.read_bytes())
        data[-1] ^= 0x01
        raw.write_bytes(data)
    return att["name"]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(OUT))
    ap.add_argument("--ref", default=str(REF))
    ap.add_argument("--no-collect", action="store_true",
                    help="复用已采集的 --out 产物（只重跑对拍/反向锚）")
    args = ap.parse_args()
    out_root = Path(args.out) if Path(args.out).is_absolute() else ROOT / args.out
    ref_root = Path(args.ref) if Path(args.ref).is_absolute() else ROOT / args.ref

    if not FIXTURE.is_file() or not IMGQA.is_file():
        raise SystemExit("先构建 fsr_own_oracle 与 imgqa（just fsr-own-oracle-gpu 会做）")
    if not ref_root.is_dir():
        raise SystemExit(f"缺少 vendor fp32 非 LUT 参考表目录 {ref_root}（先跑 just fsr-oracle-fp32）")

    if not args.no_collect:
        if out_root.exists():
            shutil.rmtree(out_root)
        rc, out = run([str(FIXTURE), "--out", str(out_root), "--device", "all",
                       "--scenario", "all"], expect=0)
        if "vvl_errors=0" not in out or "two-run bitwise=YES" not in out:
            print(out[-4000:])
            raise SystemExit("夹具输出缺 vvl_errors=0 / two-run bitwise=YES 读数")

    own_devices = json.loads((out_root / "devices.json").read_text())
    if not own_devices:
        raise SystemExit("own devices.json 为空")
    ref_devices = {d["device"]: d
                   for d in json.loads((ref_root / "devices.json").read_text())}

    if AUX.exists():
        shutil.rmtree(AUX)
    AUX.mkdir(parents=True)
    summary: list[dict] = []
    checked = 0
    for dev in own_devices:
        name = dev["device"]
        if name not in ref_devices:
            raise SystemExit(f"参考表没有同设备 {name!r}（先跑 just fsr-oracle-fp32 采全部设备）")
        own_root = resolve_path(dev["path"])
        ref_dev_root = resolve_path(ref_devices[name]["path"])
        for scn in SCENARIOS:
            own_run1 = own_root / scn / "run1"
            own_run2 = own_root / scn / "run2"
            ref_run1 = ref_dev_root / scn / "run1"
            if not own_run1.is_dir() or not ref_run1.is_dir():
                raise SystemExit(f"缺 {scn} 产物：own={own_run1} ref={ref_run1}")
            n_att = verify_sha(own_run1)
            verify_sha(own_run2)
            compare_dirs(own_run1, own_run2)
            check_own_manifest_contract(own_run1, ref_run1)
            json_path = AUX / f"{name.replace(' ', '_')}_{scn}.json"
            _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref_run1),
                          "--cand", str(own_run1), "--json", str(json_path)], expect=0)
            rep = json.loads(json_path.read_text())
            if not rep.get("pass") or not rep.get("structural", {}).get("pass"):
                raise SystemExit(f"imgqa JSON 未 PASS：{json_path}")
            rows = rep["rows"]
            if not any(r["tier"] == "A1" and r["pass"] and r["name"].startswith("prepare_inputs/")
                       for r in rows):
                raise SystemExit(f"没有 prepare_inputs A1 PASS 行：{json_path}")
            a1_prep = sum(1 for r in rows if r["tier"] == "A1" and r["pass"]
                          and r["name"].startswith("prepare_inputs/"))
            if a1_prep != 5:
                raise SystemExit(f"prepare_inputs A1 PASS 行数 {a1_prep} != 5：{json_path}")
            luma_rows = [r for r in rows if r["name"].startswith("luma_pyramid/")]
            if len(luma_rows) != 4 or not all(r["pass"] and not r.get("skipped") for r in luma_rows):
                raise SystemExit(f"luma_pyramid 4 枚内容行未全部 PASS：{json_path}")
            luma_a1 = sum(1 for r in luma_rows if r["tier"] == "A1")
            luma_a0 = sum(1 for r in luma_rows if r["tier"] == "A0")
            if luma_a1 != 1 or luma_a0 != 3:
                raise SystemExit(f"luma_pyramid 分档 A1={luma_a1}/A0={luma_a0}（期望 1/3）：{json_path}")
            scp_rows = [r for r in rows if r["name"].startswith("shading_change_pyramid/")]
            if len(scp_rows) != 7 or not all(r["pass"] and not r.get("skipped") for r in scp_rows):
                raise SystemExit(f"shading_change_pyramid 7 枚内容行未全部 PASS：{json_path}")
            scp_a0 = sum(1 for r in scp_rows if r["tier"] == "A0")
            if scp_a0 != 7:
                raise SystemExit(f"shading_change_pyramid A0 PASS 行数 {scp_a0} != 7：{json_path}")
            unv_rows = [r for r in rows if r.get("skipped")]
            if not unv_rows or any(r["pass"] for r in unv_rows):
                raise SystemExit(f"UNVERIFIED 行未全部 SKIP/不计 PASS：{json_path}")
            if any(r["name"].startswith(("prepare_inputs/", "luma_pyramid/",
                                         "shading_change_pyramid/")) for r in unv_rows):
                raise SystemExit(f"已实现 pass 出现 UNVERIFIED SKIP 行：{json_path}")
            if "PASS [UNVERIFIED]" in out:
                raise SystemExit("输出出现 PASS [UNVERIFIED]（UNVERIFIED 不得被算作 PASS）")
            summary.append({"device": name, "scenario": scn, "attachments": n_att,
                            "verified": rep.get("verifiedCount"),
                            "skipped": rep.get("skippedCount"),
                            "prepareInputsA1Pass": a1_prep,
                            "lumaPyramidA1Pass": luma_a1,
                            "lumaPyramidA0Pass": luma_a0,
                            "shadingChangePyramidA0Pass": scp_a0,
                            "deterministic": True})
            checked += 1
            print(f"  {scn}: A1 prepare_inputs PASS=5 / luma A1={luma_a1} A0={luma_a0} / "
                  f"shading_change_pyramid A0={scp_a0} / verified={rep.get('verifiedCount')} "
                  f"skipped={rep.get('skippedCount')} / deterministic=YES")
        print(f"  device {name}: {len(SCENARIOS)} 场景对拍 PASS")

    # ── 反向锚（第一台设备 + spatial_static）──────────────────────────────────────────
    first = own_devices[0]
    own_root = resolve_path(first["path"])
    ref_root_dev = resolve_path(ref_devices[first["device"]]["path"])
    src = own_root / "spatial_static" / "run1"
    ref = ref_root_dev / "spatial_static" / "run1"
    anchors: dict[str, bool] = {}

    def copy_src(tag: str) -> Path:
        d = AUX / tag
        shutil.copytree(src, d)
        return d

    # 1) A1 改 1 字节 → FAIL [A1]
    d = copy_src("a1_mut")
    name = mutate_attachment(d, lambda a: a["tier"] == "A1"
                             and a["pass"] == "prepare_inputs")
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
    if "FAIL [A1]" not in out or name not in out:
        print(out[-3000:])
        raise SystemExit("A1 反向锚未报 FAIL [A1]")
    anchors["a1_one_byte"] = True
    print(f"  反向锚 A1 改 1 字节（{name}）→ FAIL [A1] ✔")

    # 2) A0 clear-state 改 1 字节 → FAIL [A0]
    d = copy_src("a0_mut")
    name = mutate_attachment(d, lambda a: a["tier"] == "A0")
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
    if "FAIL [A0]" not in out or name not in out:
        print(out[-3000:])
        raise SystemExit("A0 反向锚未报 FAIL [A0]")
    anchors["a0_one_byte"] = True
    print(f"  反向锚 A0 clear-state 改 1 字节（{name}）→ FAIL [A0] ✔")

    # 3) 全 UNVERIFIED → 无已验证层 ⇒ 整体 FAIL（不得凑 PASS）
    d = copy_src("all_unverified")
    mp = d / "manifest.json"
    m = json.loads(mp.read_text())
    for a in m["attachments"]:
        a["tier"] = "UNVERIFIED"
        a["unverified"] = True
    mp.write_text(json.dumps(m, ensure_ascii=False, indent=2) + "\n")
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
    if "没有可判的已验证层" not in out:
        print(out[-3000:])
        raise SystemExit("全 UNVERIFIED 反向锚未报无已验证层")
    anchors["all_unverified_never_pass"] = True
    print("  反向锚 全 UNVERIFIED → 整体 FAIL（无已验证层，不得凑 PASS）✔")

    # 4) 单个 UNVERIFIED 改字节 → 仍 SKIP、无 PASS [UNVERIFIED]、rc 仍 0
    d = copy_src("unv_mut")
    name = mutate_attachment(d, lambda a: a["tier"] == "UNVERIFIED")
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=0)
    if "SKIP [UNVERIFIED]" not in out or "PASS [UNVERIFIED]" in out or name not in out:
        print(out[-3000:])
        raise SystemExit("UNVERIFIED 反向锚形态不对")
    anchors["unverified_not_pass_criterion"] = True
    print(f"  反向锚 UNVERIFIED 改字节（{name}）→ SKIP/不计 PASS、rc 仍 0 ✔")

    # 5) 新 A1 层（luma_pyramid FarthestDepthMip1）改 1 字节 → FAIL [A1]
    d = copy_src("a1_luma_mut")
    name = mutate_attachment(d, lambda a: a["tier"] == "A1"
                             and a["pass"] == "luma_pyramid")
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
    if "FAIL [A1]" not in out or name not in out:
        print(out[-3000:])
        raise SystemExit("luma_pyramid A1 反向锚未报 FAIL [A1]")
    anchors["luma_pyramid_a1_one_byte"] = True
    print(f"  反向锚 luma_pyramid A1 改 1 字节（{name}）→ FAIL [A1] ✔")

    # 6) 新 A0 内容层（shading_change_pyramid SpdMips mip0，三场景全零仍参与判据）改 1 字节 → FAIL [A0]
    d = copy_src("a0_scpyr_mut")
    name = mutate_attachment(d, lambda a: a["tier"] == "A0" and a["pass"] == "shading_change_pyramid"
                             and a["criterion"] == "content" and "SpdMips" in a["resource"])
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
    if "FAIL [A0]" not in out or name not in out:
        print(out[-3000:])
        raise SystemExit("shading_change_pyramid A0 内容反向锚未报 FAIL [A0]")
    anchors["shading_change_pyramid_a0_one_byte"] = True
    print(f"  反向锚 shading_change_pyramid A0 内容改 1 字节（{name}）→ FAIL [A0] ✔")

    (AUX / "summary.json").write_text(json.dumps(
        {"pairs": summary, "anchors": anchors, "out": str(out_root), "ref": str(ref_root)},
        ensure_ascii=False, indent=2) + "\n")
    print(f"FSR-own GPU oracle 验收通过：{checked} 组（{len(own_devices)} 设备 × "
          f"{len(SCENARIOS)} 场景）A1/A0 对拍 PASS + 两跑确定性 + 反向锚 "
          f"{len(anchors)}/{len(anchors)}；summary = {AUX / 'summary.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
