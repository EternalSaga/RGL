#!/usr/bin/env python3
"""fsr_own_gpu_check —— 阶段 3 小步 E/F 自家 GPU oracle 采集 + A1 对拍编排（stdlib-only）。

只做编排（判据本体 = `tools/fsr_own_oracle` 夹具 + `imgqa fsr-oracle` + 本脚本的确定性/
SHA/反向锚断言；不重写对拍判据）：
  1. 跑 dev-only GPU 夹具 `fsr_own_oracle`：同一 GPU 上用自家 shader SPV + 自家
     `upscale_types/params/tables/actions` 按 8 pass 顺序/绑定（fp32 非 LUT）执行
     `contract_probe` / `spatial_static` / `spatial_moving` / `temporal_smoke`（两帧、dump
     frame 1 = 非 reset 奇相位）/ `temporal_multi`（七帧、dump frame 6 = 非 reset 偶相位，
     accumulation 跨帧累积 >0.9、luma_instability 内层 4 帧历史相似度分支实际执行）
     五套场景（每场景 run1/run2）。
     夹具自身已做两跑逐文件比较；本脚本再独立复核 manifest SHA ↔ 落盘 raw、run1↔run2 逐字节。
  2. 对每个设备/场景，用 `imgqa fsr-oracle` 与 `build/fsr_oracle_fp32` 的同设备同场景参考表
     对拍：
       · A0 结构面 + clear-state（真实 GPU 清值）= 硬判据；
       · `prepare_inputs` 内容附件 + 其 final 共享图 = A1 逐位硬判据；
       · `luma_pyramid` / `shading_change_pyramid` / `shading_change` / `prepare_reactivity` /
         `luma_instability` 已实现内容（离散资源 SpdAtomicCounter/FrameInfo/SpdMips 按 vendor
         policy 标 A0，其余标 A1）= 逐位硬判据；
       · `accumulate_sharpen` / `rcas` 与 `final/shared.upscaling_output` 已实现内容 = A1
         逐位硬判据（全链 8 pass 真实数学，不应再有 SKIP 层）。
       · `temporal_smoke` / `temporal_multi`（ref nonBitExact=true，不改 imgqa 既有语义 =
         A1 差异仅 INFO）另做 **dev 严格逐字节诊断**：按附件名对齐比 raw 字节，已验证层必须
         逐字节相等（若还有 UNVERIFIED 占位则单列不计入），并落 strict JSON；
       · `temporal_multi` 参考读数反假绿：assert accumulation >0.9 像素存在、luma_instability
         的 IntermediateFp16x1 非零、LumaHistory 四槽全非零（内层分支真被覆盖）。
  3. 反向锚（副本上做）：
       · A1 附件（prepare_inputs 与 luma_pyramid FarthestDepthMip1）改 1 字节 → FAIL [A1]；
       · A0 clear-state 改 1 字节 → FAIL [A0]；
       · A0 已实现内容（shading_change_pyramid SpdMips，全零场景仍参与判据）改 1 字节 →
         FAIL [A0]；
       · 全部附件改 UNVERIFIED → 无已验证层 ⇒ 整体 FAIL（UNVERIFIED 不得凑 PASS）；
       · 副本上把单层改标 UNVERIFIED 再改字节 → 仍 SKIP、不得出现 PASS [UNVERIFIED]、rc 仍 0；
       · shading_change / prepare_reactivity / luma_instability / accumulate_sharpen / rcas /
         final.upscaling_output 的 A1 内容层各改 1 字节 → FAIL [A1]；
       · temporal_smoke 严格诊断改 1 字节（shading_change / accumulate_sharpen）→ 严格诊断报
         差异（且 imgqa 保持 nonBitExact INFO rc=0，证明未改既有语义）；
       · temporal_multi 严格诊断改 1 字节（luma_instability IntermediateFp16x1 /
         LumaHistory2、prepare_reactivity Accumulation2）→ 严格诊断报差异（imgqa 同样 INFO）。

退出码 = 0 仅当全部设备/场景对拍 PASS、两跑逐字节一致、SHA 自洽、temporal 严格诊断已验
证层逐字节相等且全部反向锚成立。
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
SCENARIOS = ("contract_probe", "spatial_static", "spatial_moving", "temporal_smoke",
             "temporal_multi")
TEMPORAL_STRICT_SCENARIOS = ("temporal_smoke", "temporal_multi")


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
    # tier 诚实标注：clear-state A0；8 个已实现 pass 的内容 + final 4 张共享图 A1
    # （其中 luma_pyramid/shading_change_pyramid 的离散资源 SpdAtomicCounter/FrameInfo/
    # SpdMips 按 vendor policy 标 A0）；未实现 pass（若将来出现）才标 UNVERIFIED。
    discrete = ("SpdAtomicCounter", "FrameInfo", "SpdMips")
    implemented_passes = ("prepare_inputs", "luma_pyramid", "shading_change_pyramid",
                          "shading_change", "prepare_reactivity", "luma_instability",
                          "accumulate_sharpen", "rcas")
    for a in m["attachments"]:
        p, c, t = a["pass"], a["criterion"], a["tier"]
        if c == "clear-state":
            if t != "A0":
                raise SystemExit(f"clear-state 附件应标 A0，实为 {t}: {a['name']}")
        elif p in implemented_passes:
            want = "A0" if any(k in a["resource"] for k in discrete) else "A1"
            if t != want:
                raise SystemExit(f"{p} 内容附件应标 {want}，实为 {t}: {a['name']}")
        elif p == "final":
            if t != "A1":
                raise SystemExit(f"final 共享图应标 A1，实为 {t}: {a['name']}")
        else:
            if t != "UNVERIFIED":
                raise SystemExit(f"未实现 pass 内容应标 UNVERIFIED，实为 {t}: {a['name']}")


def compare_temporal_strict(own_dir: Path, ref_dir: Path) -> dict:
    """temporal_smoke 的 **dev 严格逐字节诊断**（不修改 imgqa fsr-oracle 既有语义）。

    ref manifest 标 `nonBitExact=true` ⟹ imgqa fsr-oracle 下 A1 差异只报 INFO；本函数按附件名
    对齐后逐字节比较 raw 容器（header + payload），如实报告差异形态：字节数 / 首个差异偏移 /
    差异像素数。返回 `{"matched": N, "diffs": [...]}`；diffs 为空 = 全部逐字节相等。
    """
    om = json.loads((own_dir / "manifest.json").read_text())
    rm = json.loads((ref_dir / "manifest.json").read_text())
    own_by_name = {a["name"]: a for a in om["attachments"]}
    ref_by_name = {a["name"]: a for a in rm["attachments"]}
    if set(own_by_name) != set(ref_by_name):
        raise SystemExit(f"temporal 严格诊断：附件集合不一致 own={len(own_by_name)} "
                         f"ref={len(ref_by_name)}")
    diffs: list[dict] = []
    matched = 0
    verified = 0
    unverified: list[str] = []
    for name, ra in ref_by_name.items():
        oa = own_by_name[name]
        # UNVERIFIED = 未实现 pass 的占位内容（imgqa 同样显式 SKIP、不得计 PASS）：不纳入
        # 严格诊断的"已验证层"比对，单列输出；真正已实现层才按逐字节判。
        if oa.get("tier") == "UNVERIFIED":
            unverified.append(name)
            continue
        verified += 1
        rb = (ref_dir / ra["file"]).read_bytes()
        ob = (own_dir / oa["file"]).read_bytes()
        if rb == ob:
            matched += 1
            continue
        first = next(i for i, (x, y) in enumerate(zip(rb, ob)) if x != y) \
            if len(rb) == len(ob) else 0
        # payload 起点 = 64B KDXRAW01 头；逐像素统计（bpp = bytesPerPixel）
        hdr = 64
        bpp = int(ra.get("bytesPerPixel", oa.get("bytesPerPixel", 0)) or 0)
        payload_same_len = len(rb) >= hdr and len(ob) >= hdr and \
            (len(rb) - hdr) == (len(ob) - hdr)
        diff_bytes = diff_pixels = 0
        first_payload_off = -1
        if payload_same_len:
            rp, op = rb[hdr:], ob[hdr:]
            for i in range(len(rp)):
                if rp[i] != op[i]:
                    diff_bytes += 1
                    if first_payload_off < 0:
                        first_payload_off = i
            if bpp > 0:
                for p in range(0, len(rp), bpp):
                    if rp[p:p + bpp] != op[p:p + bpp]:
                        diff_pixels += 1
        diffs.append({
            "name": name,
            "pass": ra.get("pass"),
            "resource": ra.get("resource"),
            "format": ra.get("format"),
            "width": ra.get("width"),
            "height": ra.get("height"),
            "refBytes": len(rb),
            "ownBytes": len(ob),
            "firstDiffOffset": first,
            "firstPayloadDiffOffset": first_payload_off,
            "diffBytes": diff_bytes,
            "diffPixels": diff_pixels,
            "totalPixels": int(ra.get("width", 0)) * int(ra.get("height", 0)),
            "diffPixelRatio": (diff_pixels / (int(ra.get("width", 0)) * int(ra.get("height", 0))))
                if ra.get("width") and ra.get("height") else 0.0,
            "refByteAtFirst": rb[first] if first < len(rb) else None,
            "ownByteAtFirst": ob[first] if first < len(ob) else None,
        })
    return {"matched": matched, "total": verified, "unverified": unverified, "diffs": diffs}


def check_temporal_multi_coverage(ref_dir: Path) -> dict:
    """temporal_multi 参考的**内层分支覆盖读数**（反假绿：只有 reference 真的走到
    `accumulation > 0.9` 内层分支，逐位对拍才有意义）。

    断言（不满足直接 FAIL）：
      · manifest frameIndex=6、reset=false、resetAccumulation=false（非 reset 多帧）；
      · `prepare_reactivity/DilatedReactiveMasks` alpha 通道（rgba8 unorm）存在 a/255 > 0.9
        的像素（alpha >= 230），即 `luma_instability` 的 `accumulation > 0.9` 门真被跨过；
      · `luma_instability/IntermediateFp16x1`（r16_sfloat）非零元素 > 0（权重/不稳定因子
        分支产物非零 ⟹ `fLumaInstability=1` 与 4 槽历史门实际执行）；
      · `luma_instability/LumaHistory2`（rgba16_sfloat）四槽各自非零元素均 > 0
        （4 帧历史移位/存盘实际执行）。
    返回读数 dict（供 summary/log 复核）。
    """
    m = json.loads((ref_dir / "manifest.json").read_text())
    if int(m.get("frameIndex", -1)) != 6 or m.get("reset") is not False \
            or m.get("resetAccumulation") is not False:
        raise SystemExit(f"temporal_multi 参考不是 frameIndex=6 非 reset 帧：{ref_dir} "
                         f"frameIndex={m.get('frameIndex')} reset={m.get('reset')} "
                         f"resetAccumulation={m.get('resetAccumulation')}")
    by_name = {a["name"]: a for a in m["attachments"]}

    def payload(att: dict) -> bytes:
        return (ref_dir / att["file"]).read_bytes()[64:]

    masks = by_name.get("prepare_reactivity/FSR3UPSCALER_DilatedReactiveMasks")
    fp16 = by_name.get("luma_instability/FSR3UPSCALER_IntermediateFp16x1")
    hist = by_name.get("luma_instability/FSR3UPSCALER_LumaHistory2")
    if masks is None or fp16 is None or hist is None:
        raise SystemExit(f"temporal_multi 参考缺内层分支附件：{ref_dir}")
    mb = payload(masks)
    alpha = mb[3::4]
    accum_gt90 = sum(1 for a in alpha if a >= 230)
    fb = payload(fp16)
    fp16_nonzero = sum(1 for i in range(0, len(fb), 2) if fb[i] or fb[i + 1])
    hb = payload(hist)
    hist_slots = []
    for slot in range(4):
        n = 0
        for i in range(slot * 2, len(hb), 8):
            if hb[i] or hb[i + 1]:
                n += 1
        hist_slots.append(n)
    if accum_gt90 <= 0:
        raise SystemExit(f"temporal_multi 参考没有 accumulation > 0.9 像素（内层分支未覆盖）："
                         f"{ref_dir}")
    if fp16_nonzero <= 0:
        raise SystemExit(f"temporal_multi 参考 luma_instability/IntermediateFp16x1 全零"
                         f"（内层分支产物未覆盖）：{ref_dir}")
    if not all(n > 0 for n in hist_slots):
        raise SystemExit(f"temporal_multi 参考 LumaHistory2 有槽全零 {hist_slots}"
                         f"（4 帧历史未覆盖）：{ref_dir}")
    return {
        "accumulationGt0_9Pixels": accum_gt90,
        "totalPixels": len(alpha),
        "lumaInstabilityIntermediateNonzero": fp16_nonzero,
        "lumaHistoryNonzeroPerSlot": hist_slots,
        "lumaHistoryTotalElementsPerSlot": len(hb) // 8,
    }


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
            sc_rows = [r for r in rows if r["name"].startswith("shading_change/")]
            if len(sc_rows) != 1 or not all(r["pass"] and not r.get("skipped")
                                            and r["tier"] == "A1" for r in sc_rows):
                raise SystemExit(f"shading_change 1 枚 A1 内容行未全部 PASS：{json_path}")
            pr_rows = [r for r in rows if r["name"].startswith("prepare_reactivity/")]
            if len(pr_rows) != 3 or not all(r["pass"] and not r.get("skipped")
                                            and r["tier"] == "A1" for r in pr_rows):
                raise SystemExit(f"prepare_reactivity 3 枚 A1 内容行未全部 PASS：{json_path}")
            li_rows = [r for r in rows if r["name"].startswith("luma_instability/")]
            if len(li_rows) != 2 or not all(r["pass"] and not r.get("skipped")
                                            and r["tier"] == "A1" for r in li_rows):
                raise SystemExit(f"luma_instability 2 枚 A1 内容行未全部 PASS：{json_path}")
            acc_rows = [r for r in rows if r["name"].startswith("accumulate_sharpen/")]
            if len(acc_rows) != 2 or not all(r["pass"] and not r.get("skipped")
                                             and r["tier"] == "A1" for r in acc_rows):
                raise SystemExit(f"accumulate_sharpen 2 枚 A1 内容行未全部 PASS：{json_path}")
            rcas_rows = [r for r in rows if r["name"].startswith("rcas/")]
            if len(rcas_rows) != 1 or not all(r["pass"] and not r.get("skipped")
                                              and r["tier"] == "A1" for r in rcas_rows):
                raise SystemExit(f"rcas 1 枚 A1 内容行未全部 PASS：{json_path}")
            final_out_rows = [r for r in rows
                              if r["name"] == "final/shared.upscaling_output"]
            if len(final_out_rows) != 1 or not all(r["pass"] and not r.get("skipped")
                                                   and r["tier"] == "A1"
                                                   for r in final_out_rows):
                raise SystemExit(f"final/shared.upscaling_output 1 枚 A1 未 PASS：{json_path}")
            unv_rows = [r for r in rows if r.get("skipped")]
            if unv_rows:
                raise SystemExit(f"全链 8 pass 已实现，不应再有 SKIP/UNVERIFIED 行："
                                 f"{json_path}（{len(unv_rows)} 枚）")
            if rep.get("skippedCount") != 0:
                raise SystemExit(f"skippedCount={rep.get('skippedCount')} != 0：{json_path}")
            if "PASS [UNVERIFIED]" in out:
                raise SystemExit("输出出现 PASS [UNVERIFIED]（UNVERIFIED 不得被算作 PASS）")
            coverage_info = None
            if scn == "temporal_multi":
                # 反假绿：参考必须真的覆盖 accumulation>0.9 内层分支/非零历史（否则逐位对拍是空判）
                coverage_info = check_temporal_multi_coverage(ref_run1)
                print(f"  temporal_multi 内层分支覆盖读数：accumulation>0.9 像素="
                      f"{coverage_info['accumulationGt0_9Pixels']}/{coverage_info['totalPixels']}"
                      f" / luma_instability IntermediateFp16x1 非零="
                      f"{coverage_info['lumaInstabilityIntermediateNonzero']}"
                      f" / LumaHistory2 四槽非零={coverage_info['lumaHistoryNonzeroPerSlot']}"
                      f"/{coverage_info['lumaHistoryTotalElementsPerSlot']}")
            strict_info = None
            if scn in TEMPORAL_STRICT_SCENARIOS:
                # 时域非硬门槛场景的 dev 严格逐字节诊断（不改 imgqa nonBitExact 语义）
                strict = compare_temporal_strict(own_run1, ref_run1)
                spath = AUX / f"{name.replace(' ', '_')}_{scn}_strict.json"
                spath.write_text(json.dumps(strict, ensure_ascii=False, indent=2) + "\n")
                strict_info = {"matched": strict["matched"], "total": strict["total"],
                               "unverified": strict.get("unverified", []),
                               "diffCount": len(strict["diffs"]), "json": str(spath)}
                if strict["diffs"]:
                    for d in strict["diffs"]:
                        print(f"    [temporal-strict DIFF] {d['name']} {d['format']} "
                              f"{d['width']}x{d['height']} diffBytes={d['diffBytes']} "
                              f"firstOffset={d['firstDiffOffset']} "
                              f"firstPayloadOffset={d['firstPayloadDiffOffset']} "
                              f"diffPixels={d['diffPixels']}/{d['totalPixels']} "
                              f"ratio={d['diffPixelRatio']:.6g}")
                    raise SystemExit(
                        f"{scn} 严格逐字节诊断发现 {len(strict['diffs'])} 枚附件差异"
                        f"（详见 {spath}；imgqa nonBitExact 语义未改）")
                print(f"  {scn} 严格逐字节诊断：{strict['matched']}/{strict['total']} "
                      f"已验证层逐字节相等（UNVERIFIED 占位 {len(strict.get('unverified', []))} 枚"
                      f"不计入；dev 严格诊断；ref nonBitExact=true 未改 imgqa 语义）")
            summary.append({"device": name, "scenario": scn, "attachments": n_att,
                            "verified": rep.get("verifiedCount"),
                            "skipped": rep.get("skippedCount"),
                            "prepareInputsA1Pass": a1_prep,
                            "lumaPyramidA1Pass": luma_a1,
                            "lumaPyramidA0Pass": luma_a0,
                            "shadingChangePyramidA0Pass": scp_a0,
                            "shadingChangeA1Pass": len(sc_rows),
                            "prepareReactivityA1Pass": len(pr_rows),
                            "lumaInstabilityA1Pass": len(li_rows),
                            "accumulateSharpenA1Pass": len(acc_rows),
                            "rcasA1Pass": len(rcas_rows),
                            "finalUpscalingOutputA1Pass": len(final_out_rows),
                            "temporalStrict": strict_info,
                            "innerBranchCoverage": coverage_info,
                            "deterministic": True})
            checked += 1
            print(f"  {scn}: A1 prepare_inputs PASS=5 / luma A1={luma_a1} A0={luma_a0} / "
                  f"shading_change_pyramid A0={scp_a0} / shading_change A1={len(sc_rows)} / "
                  f"prepare_reactivity A1={len(pr_rows)} / luma_instability A1={len(li_rows)} / "
                  f"accumulate_sharpen A1={len(acc_rows)} / rcas A1={len(rcas_rows)} / "
                  f"final.upscaling_output A1={len(final_out_rows)} / "
                  f"verified={rep.get('verifiedCount')} skipped={rep.get('skippedCount')} / "
                  f"deterministic=YES")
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
    #    全链实现后候选已无 UNVERIFIED 层；在副本上把一枚 A1 层显式改标 UNVERIFIED
    #    （保留 UNVERIFIED→SKIP 语义的覆盖，不删既有反向锚）。
    d = copy_src("unv_mut")
    mp = d / "manifest.json"
    m = json.loads(mp.read_text())
    unv_pick = next(a for a in m["attachments"] if a["tier"] == "A1")
    unv_pick["tier"] = "UNVERIFIED"
    unv_pick["unverified"] = True
    mp.write_text(json.dumps(m, ensure_ascii=False, indent=2) + "\n")
    name = mutate_attachment(d, lambda a: a["name"] == unv_pick["name"])
    _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=0)
    if "SKIP [UNVERIFIED]" not in out or "PASS [UNVERIFIED]" in out or name not in out:
        print(out[-3000:])
        raise SystemExit("UNVERIFIED 反向锚形态不对")
    anchors["unverified_not_pass_criterion"] = True
    print(f"  反向锚 单层改标 UNVERIFIED 再改字节（{name}）→ SKIP/不计 PASS、rc 仍 0 ✔")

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

    # 7-9) 新 3 pass 的 A1 内容层各改 1 字节 → FAIL [A1]
    for pass_label in ("shading_change", "prepare_reactivity", "luma_instability"):
        d = copy_src(f"a1_{pass_label}_mut")
        name = mutate_attachment(d, lambda a, p=pass_label: a["tier"] == "A1"
                                 and a["pass"] == p)
        _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
        if "FAIL [A1]" not in out or name not in out:
            print(out[-3000:])
            raise SystemExit(f"{pass_label} A1 反向锚未报 FAIL [A1]")
        anchors[f"{pass_label}_a1_one_byte"] = True
        print(f"  反向锚 {pass_label} A1 改 1 字节（{name}）→ FAIL [A1] ✔")

    # 9b) 小步 H 新增全链层：accumulate_sharpen / rcas / final.upscaling_output 各改 1 字节 → FAIL [A1]
    for label, picker in (
            ("accumulate_sharpen", lambda a: a["tier"] == "A1"
             and a["pass"] == "accumulate_sharpen"),
            ("rcas", lambda a: a["tier"] == "A1" and a["pass"] == "rcas"),
            ("final_upscaling_output", lambda a: a["tier"] == "A1"
             and a["pass"] == "final" and a["resource"] == "shared.upscaling_output")):
        d = copy_src(f"a1_{label}_mut")
        name = mutate_attachment(d, picker)
        _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(ref), "--cand", str(d)], expect=1)
        if "FAIL [A1]" not in out or name not in out:
            print(out[-3000:])
            raise SystemExit(f"{label} A1 反向锚未报 FAIL [A1]")
        anchors[f"{label}_a1_one_byte"] = True
        print(f"  反向锚 {label} A1 改 1 字节（{name}）→ FAIL [A1] ✔")

    # 10) temporal 严格逐字节诊断反向锚：改 1 字节必在严格诊断报差异（imgqa 既有语义仍 rc=0）
    temporal_src = own_root / "temporal_smoke" / "run1"
    temporal_ref = ref_root_dev / "temporal_smoke" / "run1"
    for label, picker in (
            ("shading_change", lambda a: a["tier"] == "A1"
             and a["pass"] == "shading_change"),
            ("accumulate_sharpen", lambda a: a["tier"] == "A1"
             and a["pass"] == "accumulate_sharpen")):
        d = AUX / f"temporal_strict_mut_{label}"
        shutil.copytree(temporal_src, d)
        name = mutate_attachment(d, picker)
        strict_mut = compare_temporal_strict(d, temporal_ref)
        if not strict_mut["diffs"] or name not in [x["name"] for x in strict_mut["diffs"]]:
            raise SystemExit(f"temporal 严格诊断反向锚（{label}）未检出 1 字节改动")
        _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(temporal_ref),
                      "--cand", str(d)], expect=0)
        if "INFO [A1]" not in out or "nonBitExact" not in out:
            print(out[-3000:])
            raise SystemExit(f"temporal 反向锚（{label}）：imgqa nonBitExact INFO 语义被改变")
        anchors[f"temporal_strict_one_byte_{label}"] = True
        print(f"  反向锚 temporal_smoke 严格诊断改 1 字节（{label}: {name}）→ 严格诊断报差异、"
              f"imgqa 保持 nonBitExact INFO rc=0 ✔")

    # 11) temporal_multi 严格诊断反向锚（新场景：内层分支非零层 + accumulation 层改 1 字节必检出）
    multi_src = own_root / "temporal_multi" / "run1"
    multi_ref = ref_root_dev / "temporal_multi" / "run1"
    for label, picker in (
            ("luma_instability_intermediate",
             lambda a: a["tier"] == "A1" and a["pass"] == "luma_instability"
             and a["resource"] == "FSR3UPSCALER_IntermediateFp16x1"),
            ("luma_instability_history",
             lambda a: a["tier"] == "A1" and a["pass"] == "luma_instability"
             and a["resource"] == "FSR3UPSCALER_LumaHistory2"),
            ("prepare_reactivity_accumulation",
             lambda a: a["tier"] == "A1" and a["pass"] == "prepare_reactivity"
             and a["resource"] == "FSR3UPSCALER_Accumulation2")):
        d = AUX / f"temporal_multi_strict_mut_{label}"
        shutil.copytree(multi_src, d)
        name = mutate_attachment(d, picker)
        strict_mut = compare_temporal_strict(d, multi_ref)
        if not strict_mut["diffs"] or name not in [x["name"] for x in strict_mut["diffs"]]:
            raise SystemExit(f"temporal_multi 严格诊断反向锚（{label}）未检出 1 字节改动")
        _, out = run([str(IMGQA), "fsr-oracle", "--ref", str(multi_ref),
                      "--cand", str(d)], expect=0)
        if "INFO [A1]" not in out or "nonBitExact" not in out:
            print(out[-3000:])
            raise SystemExit(f"temporal_multi 反向锚（{label}）：imgqa nonBitExact INFO 语义被改变")
        anchors[f"temporal_multi_strict_one_byte_{label}"] = True
        print(f"  反向锚 temporal_multi 严格诊断改 1 字节（{label}: {name}）→ 严格诊断报差异、"
              f"imgqa 保持 nonBitExact INFO rc=0 ✔")

    (AUX / "summary.json").write_text(json.dumps(
        {"pairs": summary, "anchors": anchors, "out": str(out_root), "ref": str(ref_root)},
        ensure_ascii=False, indent=2) + "\n")
    print(f"FSR-own GPU oracle 验收通过：{checked} 组（{len(own_devices)} 设备 × "
          f"{len(SCENARIOS)} 场景）A1/A0 对拍 PASS + 两跑确定性 + 反向锚 "
          f"{len(anchors)}/{len(anchors)}；summary = {AUX / 'summary.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
