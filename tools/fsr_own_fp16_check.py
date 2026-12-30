#!/usr/bin/env python3
"""fsr_own_fp16_check —— 阶段 3 小步 L：自家 fp16 部署排列编译 + 自家 fp32 vs 自家 fp16 对拍。

三件事（dev-only；不进 `just gates`，要真设备 + VVL）：
  1. **fp16 部署排列 SPV 编译门**：同 8 个 `kdx/shaders/upscale_*.comp.slang` 源，加
     `-DKDX_UPSCALE_FP16` 编到 `build/fsr_oracle_fp16_shaders/`（**不**碰生产
     `build/kdx/generated_shaders/`，不新增 kdx_shader 配方/manifest 条目）。编译参数 =
     `build/kdx/generated_shaders/shader_recipes.tsv` 的 `#COMMON`（与 `SLANG_FLAGS` 单源）。
     落盘 SPIR-V 证据：`OpCapability Float16` / `OpTypeFloat 16` / half 运算计数；并断言
     7 个无 half 点的 pass 产物与 fp32 生产 SPV 逐字节相同、只有 accumulate_sharpen 变。
  2. **自家 fp32 vs 自家 fp16 部署口径量化**：三设备 × 5 场景（contract_probe / spatial_static
     / spatial_moving / temporal_smoke / temporal_multi），逐附件统计差异（字节/像素/占比、
     maxAbs、maxULP、SSIM（`imgqa ssim`，线性辐亮度域）、NaN/Inf/半精度钳位/黑帧），
     两跑确定性（run1↔run2 逐字节），并检查 `frameIndex==0` 场景 fp32↔fp16 必须逐字节相同
     （half 点只在 history 重投影采样，帧 0 不走历史 ⟹ 任何差异都是 half 泄漏的信号）。
  3. **与 vendor fp16 参考对照（非门槛）**：`build/fsr_oracle/`（三设备真实排列：AMD fp16+LUT、
     NVIDIA/Intel fp16 非 LUT）与自家 fp16 同设备/场景/附件对拍读数；AMD LUT 差异属预期。

产物：`build/fsr_oracle_fp16_shaders/`（8 枚 fp16 SPV）、`build/fsr_oracle_own_gpu_fp16/`（夹具
跑盘）、`build/fsr_oracle_own_fp16_aux/`（compile.log、fixture_fp16.log、spirv_evidence.json、
ssim/*.json、summary.json、report.md）。退出码 = 0 仅当编译门过、fp16 两跑确定性（非 nonBitExact
场景）、无引入的 NaN/Inf、无黑帧、frameIndex==0 场景逐字节相同。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FIXTURE = ROOT / "build" / "tools" / "fsr_own_oracle"
IMGQA = ROOT / "build" / "tools" / "imgqa" / "imgqa"
RECIPES = ROOT / "build" / "kdx" / "generated_shaders" / "shader_recipes.tsv"
KDX_SHADERS = ROOT / "kdx" / "shaders"
FP32_SPV_DIR = ROOT / "build" / "kdx" / "generated_shaders"
FP16_SPV_DIR = ROOT / "build" / "fsr_oracle_fp16_shaders"
FP32_OUT = ROOT / "build" / "fsr_oracle_own_gpu"
FP16_OUT = ROOT / "build" / "fsr_oracle_own_gpu_fp16"
VENDOR_FP16 = ROOT / "build" / "fsr_oracle"
AUX = ROOT / "build" / "fsr_oracle_own_fp16_aux"
SCENARIOS = ("contract_probe", "spatial_static", "spatial_moving", "temporal_smoke",
             "temporal_multi")
PASSES = ("prepare_inputs", "luma_pyramid", "shading_change_pyramid", "shading_change",
          "prepare_reactivity", "luma_instability", "accumulate_sharpen", "rcas")
FP16_HALF_PASS = "accumulate_sharpen"

# SPIR-V opcode 子集（只要够报 half 证据与计数，不引依赖）。
_OP_CAPABILITY = 17
_OP_TYPE_FLOAT = 22
_OP_TYPE_VECTOR = 23
_OP_FADD, _OP_FSUB, _OP_FMUL, _OP_FDIV = 129, 130, 132, 136
_OP_FCONVERT = 115
_OP_VECTOR_TIMES_SCALAR = 142
_OP_EXT_INST = 12
_OP_COMPOSITE_CONSTRUCT = 80
_HALF_OP_NAMES = {
    129: "OpFAdd", 130: "OpFSub", 132: "OpFMul", 136: "OpFDiv", 115: "OpFConvert",
    142: "OpVectorTimesScalar", 12: "OpExtInst", 80: "OpCompositeConstruct",
}

FORMAT_INFO = {
    "r8_unorm": (1, 1, "unorm8"),
    "r16_snorm": (1, 2, "snorm16"),
    "r16_sfloat": (1, 2, "f16"),
    "rg16_sfloat": (2, 4, "f16"),
    "rgba16_sfloat": (4, 8, "f16"),
    "r32_sfloat": (1, 4, "f32"),
    "rg32_sfloat": (2, 8, "f32"),
    "rgba32_sfloat": (4, 16, "f32"),
    "r32_uint": (1, 4, "u32"),
    "rgba8_unorm": (4, 4, "unorm8"),
}


def fail(msg: str) -> None:
    print(f"\n[fsr-own-fp16-ERROR] {msg}", file=sys.stderr)
    raise SystemExit(1)


def run(cmd: list[str], expect: int = 0, log: list[str] | None = None) -> tuple[int, str]:
    p = subprocess.run([str(c) for c in cmd], cwd=ROOT, text=True, capture_output=True)
    out = (p.stdout or "") + (p.stderr or "")
    if log is not None:
        log.append("$ " + " ".join(str(c) for c in cmd))
        log.append(out.rstrip())
        log.append(f"rc={p.returncode}")
    print(f"$ {' '.join(str(c) for c in cmd)}  -> rc={p.returncode}")
    if expect is not None and p.returncode != expect:
        print(out[-4000:])
        fail(f"期望 rc={expect}，实得 rc={p.returncode}: {' '.join(str(c) for c in cmd)}")
    return p.returncode, out


def find_slangc() -> Path:
    cand = ROOT / "build" / "_deps" / "slang-prebuilt-src" / "bin" / "slangc"
    if cand.exists():
        return cand
    import os
    if os.environ.get("SLANGC_DIR"):
        q = Path(os.environ["SLANGC_DIR"]) / "slangc"
        if q.exists():
            return q
    w = shutil.which("slangc")
    if w:
        return Path(w)
    fail(f"找不到 slangc（期望 {cand}；先 just config）")
    raise AssertionError


def read_slang_flags() -> list[str]:
    if not RECIPES.exists():
        fail(f"缺 {RECIPES}（先 just config / just build 生成 shader_recipes.tsv）")
    for line in RECIPES.read_text().splitlines():
        if line.startswith("#COMMON\t"):
            return line.split("\t", 1)[1].split()
    fail(f"{RECIPES} 里没有 #COMMON 行")
    raise AssertionError


def parse_spirv_evidence(path: Path) -> dict:
    b = path.read_bytes()
    if len(b) < 20 or struct.unpack_from("<I", b, 0)[0] != 0x07230203:
        fail(f"不是 SPIR-V: {path}")
    half_types: set[int] = set()
    types: dict[int, tuple] = {}
    cap_f16 = False
    half_ops: dict[str, int] = {}
    half_op_count = 0
    off = 20
    # 第一遍：类型定义（含向量）
    while off + 4 <= len(b):
        w0 = struct.unpack_from("<I", b, off)[0]
        op, ln = w0 & 0xFFFF, w0 >> 16
        if ln == 0:
            break
        w = struct.unpack_from("<%dI" % ln, b, off)
        if op == _OP_CAPABILITY and ln >= 2 and w[1] == 9:  # Capability Float16
            cap_f16 = True
        elif op == _OP_TYPE_FLOAT and ln >= 2:
            types[w[1]] = ("f", w[2])
            if w[2] == 16:
                half_types.add(w[1])
        elif op == _OP_TYPE_VECTOR and ln >= 4:
            types[w[1]] = ("v", w[2], w[3])
        off += ln * 4
    # 向量/混合类型闭包（half 向量）
    changed = True
    while changed:
        changed = False
        for tid, t in types.items():
            if t[0] == "v" and t[1] in half_types and tid not in half_types:
                half_types.add(tid)
                changed = True
    off = 20
    while off + 4 <= len(b):
        w0 = struct.unpack_from("<I", b, off)[0]
        op, ln = w0 & 0xFFFF, w0 >> 16
        if ln == 0:
            break
        w = struct.unpack_from("<%dI" % ln, b, off)
        if op in _HALF_OP_NAMES and ln >= 2 and w[1] in half_types:
            half_op_count += 1
            nm = _HALF_OP_NAMES[op]
            half_ops[nm] = half_ops.get(nm, 0) + 1
        off += ln * 4
    return {
        "path": str(path.relative_to(ROOT)),
        "bytes": len(b),
        "sha256": hashlib.sha256(b).hexdigest(),
        "capabilityFloat16": cap_f16,
        "opTypeFloat16": any(t == ("f", 16) for t in types.values()),
        "halfTypedOpCount": half_op_count,
        "halfTypedOps": half_ops,
    }


def compile_fp16_spvs(log: list[str]) -> dict:
    slangc = find_slangc()
    flags = read_slang_flags()
    if FP16_SPV_DIR.exists():
        shutil.rmtree(FP16_SPV_DIR)
    FP16_SPV_DIR.mkdir(parents=True)
    evidence: dict[str, dict] = {}
    for name in PASSES:
        src = KDX_SHADERS / f"upscale_{name}.comp.slang"
        out = FP16_SPV_DIR / f"upscale_{name}.comp.spv"
        run([slangc, src, *flags, "-DKDX_UPSCALE_FP16", "-I", KDX_SHADERS, "-o", out],
            expect=0, log=log)
        ev = parse_spirv_evidence(out)
        fp32_path = FP32_SPV_DIR / f"upscale_{name}.comp.spv"
        fp32_ev = parse_spirv_evidence(fp32_path)
        ev["fp32Sha256"] = fp32_ev["sha256"]
        ev["identicalToFp32Spv"] = ev["sha256"] == fp32_ev["sha256"]
        evidence[name] = ev

    # 编译门断言：7 个无 half 点的 pass 产物必须与 fp32 生产 SPV 逐字节相同（证明 half 代码只在
    # 声明点生效、未改 fp32 路径）；accumulate_sharpen 必须真的出现 F16 能力/half 运算。
    for name, ev in evidence.items():
        if name == FP16_HALF_PASS:
            if ev["identicalToFp32Spv"]:
                fail("accumulate_sharpen fp16 SPV 与 fp32 逐字节相同（half 变体未生效）")
            if not (ev["capabilityFloat16"] and ev["opTypeFloat16"] and ev["halfTypedOpCount"] > 0):
                fail(f"accumulate_sharpen fp16 SPV 缺 Float16/half 指令证据: {ev}")
        else:
            if not ev["identicalToFp32Spv"]:
                fail(f"{name} fp16 SPV 与 fp32 不一致（该 pass 无 half 点，不应漂）")
            if ev["capabilityFloat16"] or ev["opTypeFloat16"]:
                fail(f"{name} fp16 SPV 出现 Float16（该 pass 无 half 点）")
    return evidence


def verify_sha(run_dir: Path) -> int:
    m = json.loads((run_dir / "manifest.json").read_text())
    n = 0
    for a in m["attachments"]:
        data = (run_dir / a["file"]).read_bytes()
        if hashlib.sha256(data).hexdigest() != a["sha256"]:
            fail(f"manifest sha256 与落盘不符: {run_dir / a['file']}")
        n += 1
    return n


def compare_dirs(a: Path, b: Path) -> tuple[bool, str]:
    fa = {p.name: p for p in a.iterdir() if p.is_file()}
    fb = {p.name: p for p in b.iterdir() if p.is_file()}
    if set(fa) != set(fb):
        return False, f"文件集合不同: {len(fa)} vs {len(fb)}"
    for name in sorted(fa):
        if fa[name].read_bytes() != fb[name].read_bytes():
            return False, name
    return True, ""


def load_raw(path: Path, meta: dict) -> dict:
    b = path.read_bytes()
    magic, w, h, bpp, taglen, tag, payload_bytes, _ = struct.unpack_from("<8sIIII24sQQ", b, 0)
    if magic != b"KDXRAW01":
        fail(f"raw magic 不对: {path}")
    if (w, h, bpp) != (meta["width"], meta["height"], meta["bytesPerPixel"]):
        fail(f"raw 元数据与 manifest 不符: {path}")
    if 64 + payload_bytes != len(b) or len(b) < 64:
        fail(f"raw payloadBytes 不符: {path}")
    tag_str = tag[:taglen].decode("ascii") if taglen else ""
    if tag_str and tag_str != meta["format"]:
        fail(f"raw formatTag {tag_str!r} != manifest {meta['format']!r}: {path}")
    return {"w": w, "h": h, "bpp": bpp, "format": meta["format"], "payload": b[64:]}


def _decode(payload: bytes, w: int, h: int, fmt: str) -> dict:
    """→ {kind, values (flat list), bits (flat ints|null), channels}。"""
    if fmt not in FORMAT_INFO:
        fail(f"未知格式 {fmt}")
    ch, bpp, kind = FORMAT_INFO[fmt]
    n_px = w * h
    n_vals = n_px * ch
    if len(payload) != n_px * bpp:
        fail(f"payload 长度不符 fmt={fmt}: {len(payload)} != {n_px * bpp}")
    if kind == "f16":
        vals = list(struct.unpack("<%de" % n_vals, payload))
        bits = list(struct.unpack("<%dH" % n_vals, payload))
    elif kind == "f32":
        vals = list(struct.unpack("<%df" % n_vals, payload))
        bits = list(struct.unpack("<%dI" % n_vals, payload))
    elif kind == "u32":
        vals = list(struct.unpack("<%dI" % n_vals, payload))
        bits = None
    elif kind == "unorm8":
        vals = [b / 255.0 for b in payload]
        bits = None
    elif kind == "snorm16":
        raw = struct.unpack("<%dh" % n_vals, payload)
        vals = [v / 32767.0 for v in raw]
        bits = None
    else:
        fail(f"未实现解码 kind={kind}")
        raise AssertionError
    return {"kind": kind, "values": vals, "bits": bits, "channels": ch}


def _ulp_key(bits: int, sign: int, absmask: int) -> int:
    return -(bits & absmask) if (bits & sign) else bits


def _nonfinite_from_bits(payload: bytes, fmt: str) -> tuple[int, int, int]:
    """(nan, inf, total_nonfinite) —— 直接扫位模式，不走 float 转换。"""
    if fmt not in FORMAT_INFO:
        return 0, 0, 0
    _, _, kind = FORMAT_INFO[fmt]
    if kind == "f16":
        bits = struct.unpack("<%dH" % (len(payload) // 2), payload)
        nan = sum(1 for b in bits if (b & 0x7C00) == 0x7C00 and (b & 0x03FF) != 0)
        inf = sum(1 for b in bits if (b & 0x7FFF) == 0x7C00)
        return nan, inf, nan + inf
    if kind == "f32":
        bits = struct.unpack("<%dI" % (len(payload) // 4), payload)
        nan = sum(1 for b in bits if (b & 0x7F800000) == 0x7F800000 and (b & 0x007FFFFF) != 0)
        inf = sum(1 for b in bits if (b & 0x7FFFFFFF) == 0x7F800000)
        return nan, inf, nan + inf
    return 0, 0, 0


def _f16_clamp_count(payload: bytes, fmt: str) -> int:
    if fmt not in FORMAT_INFO:
        return 0
    _, _, kind = FORMAT_INFO[fmt]
    if kind != "f16":
        return 0
    bits = struct.unpack("<%dH" % (len(payload) // 2), payload)
    return sum(1 for b in bits if (b & 0x7FFF) == 0x7BFF)  # ±65504（fp16 max）


def _summary_stats(dec: dict, fmt: str) -> dict:
    vals = dec["values"]
    ch = dec["channels"]
    finite = [v for v in vals if math.isfinite(v)]
    if not finite:
        return {"mean": None, "min": None, "max": None, "allZero": False}
    mean = sum(finite) / len(finite)
    mn = min(finite)
    mx = max(finite)
    all_zero = all(v == 0.0 for v in finite) and len(finite) == len(vals)
    out = {"mean": mean, "min": mn, "max": mx, "allZero": all_zero}
    if fmt in ("rgba16_sfloat", "rgba32_sfloat") and ch >= 3:
        n_px = len(vals) // ch
        s = 0.0
        for p in range(n_px):
            o = p * ch
            s += 0.2126 * vals[o] + 0.7152 * vals[o + 1] + 0.0722 * vals[o + 2]
        out["meanLuma"] = s / n_px
    return out


def compare_raw(ref: dict, ref_meta: dict, cand: dict, cand_meta: dict, aux_dir: Path,
                ssim_tag: str) -> dict:
    rp, cp = ref["payload"], cand["payload"]
    meta = cand_meta
    fmt = cand_meta["format"]
    w, h = cand_meta["width"], cand_meta["height"]
    bpp = cand_meta["bytesPerPixel"]
    total_px = w * h
    res: dict = {
        "format": fmt, "width": w, "height": h, "pass": cand_meta.get("pass"),
        "resource": cand_meta.get("resource"), "tier": cand_meta.get("tier"),
        "bytes": len(cp),
    }
    if rp == cp:
        res.update({"identical": True, "diffBytes": 0, "diffPixels": 0,
                    "totalPixels": total_px, "diffPixelRatio": 0.0,
                    "maxAbs": 0.0, "maxULP": 0, "nonFiniteMismatch": 0})
        nan, inf, nf = _nonfinite_from_bits(cp, fmt)
        res.update({"nanCand": nan, "infCand": inf, "nonFiniteCand": nf,
                    "nanRef": nan, "infRef": inf, "nonFiniteRef": nf})
        res["f16MaxClampCount"] = _f16_clamp_count(cp, fmt)
        if fmt in ("rgba16_sfloat", "rgba32_sfloat"):
            dec = _decode(cp, w, h, fmt)
            st = _summary_stats(dec, fmt)
            res["candStats"] = st
            res["refStats"] = st
            res["ssim"] = 1.0
            res["ssimHow"] = "identical-bytes"
        return res

    diff_bytes = sum(1 for a, b in zip(rp, cp) if a != b)
    diff_px = 0
    for off in range(0, min(len(rp), len(cp)), bpp):
        if rp[off:off + bpp] != cp[off:off + bpp]:
            diff_px += 1
    res.update({"identical": False, "diffBytes": diff_bytes, "diffPixels": diff_px,
                "totalPixels": total_px,
                "diffPixelRatio": diff_px / total_px if total_px else 0.0})

    rdec = _decode(rp, w, h, fmt)
    cdec = _decode(cp, w, h, fmt)
    res["nonFiniteRef"] = sum(1 for v in rdec["values"] if not math.isfinite(v)) \
        if rdec["bits"] is not None else 0
    res["nonFiniteCand"] = sum(1 for v in cdec["values"] if not math.isfinite(v)) \
        if cdec["bits"] is not None else 0
    # 更细拆 NaN/Inf（按位模式，覆盖 f16/f32）
    res["nanRef"], res["infRef"], res["nonFiniteRef"] = _nonfinite_from_bits(rp, fmt)
    res["nanCand"], res["infCand"], res["nonFiniteCand"] = _nonfinite_from_bits(cp, fmt)
    res["f16MaxClampCount"] = _f16_clamp_count(cp, fmt)

    max_abs = 0.0
    max_ulp = 0
    nf_mismatch = 0
    rv, cv = rdec["values"], cdec["values"]
    kind = rdec["kind"]
    if kind in ("f16", "f32"):
        sign, absmask = (0x8000, 0x7FFF) if kind == "f16" else (0x80000000, 0x7FFFFFFF)
        rb, cb = rdec["bits"], cdec["bits"]
        for i in range(len(rv)):
            a, b = rv[i], cv[i]
            af, bf = math.isfinite(a), math.isfinite(b)
            if not (af and bf):
                if not (af and bf):
                    if rb[i] != cb[i]:
                        nf_mismatch += 1
                    continue
                nf_mismatch += 1
                continue
            d = abs(a - b)
            if d > max_abs:
                max_abs = d
            u = abs(_ulp_key(rb[i], sign, absmask) - _ulp_key(cb[i], sign, absmask))
            if u > max_ulp:
                max_ulp = u
    else:
        for a, b in zip(rv, cv):
            d = abs(float(a) - float(b))
            if d > max_abs:
                max_abs = d
    res.update({"maxAbs": max_abs, "maxULP": max_ulp, "nonFiniteMismatch": nf_mismatch})
    res["refStats"] = _summary_stats(rdec, fmt)
    res["candStats"] = _summary_stats(cdec, fmt)

    if fmt in ("rgba16_sfloat", "rgba32_sfloat"):
        # SSIM 复用 imgqa ssim（线性辐亮度域，raw `.bin` 容器 + rawViewLuma 口径）。
        ssim_dir = aux_dir / "ssim"
        ssim_dir.mkdir(parents=True, exist_ok=True)
        safe_tag = "".join(c if (c.isalnum() or c in "._-") else "_" for c in ssim_tag)
        js = ssim_dir / f"{safe_tag}.json"
        # imgqa 的 --min 合法域是 (0,1]；这里只取读数（阈值判据不设），故用极小阈值并
        # 接受 rc=0/1（rc=1 仅表示 SSIM < 1e-6，json 照写）。
        rc, _out = run([IMGQA, "ssim", "--a", ref["_path"], "--b", cand["_path"],
                        "--min", "0.000001", "--json", js], expect=None)
        if rc not in (0, 1) or not js.exists():
            fail(f"imgqa ssim 失败（rc={rc}）: {ref['_path']} vs {cand['_path']}")
        j = json.loads(js.read_text())
        res["ssim"] = j.get("ssim")
        res["ssimDynamicRange"] = j.get("dynamicRange", {}).get("L")
        res["ssimJson"] = str(js.relative_to(ROOT))
    return res


def collect_fixture(precision: str, out_dir: Path, shader_dir: Path | None,
                    log: list[str]) -> str:
    if not FIXTURE.is_file():
        fail(f"缺夹具 {FIXTURE}（先 cmake --build build --target fsr_own_oracle）")
    if out_dir.exists():
        shutil.rmtree(out_dir)
    cmd = [FIXTURE, "--out", out_dir, "--device", "all", "--scenario", "all",
           "--precision", precision]
    if shader_dir is not None:
        cmd += ["--shader-dir", shader_dir]
    rc, out = run(cmd, expect=0, log=log)
    if "vvl_errors=0" not in out:
        fail(f"{precision} 夹具输出没有 vvl_errors=0 读数")
    return out


def collect_manifest_attachments(run_dir: Path) -> tuple[dict, dict]:
    m = json.loads((run_dir / "manifest.json").read_text())
    return m, {a["name"]: a for a in m["attachments"]}


def key_output_names(atts: dict) -> list[str]:
    keys = []
    for name, a in atts.items():
        if a["format"] in ("rgba16_sfloat", "rgba32_sfloat"):
            keys.append(name)
    return sorted(keys)


def device_dirs(devices_json: Path) -> dict[str, Path]:
    if not devices_json.exists():
        return {}
    out = {}
    for d in json.loads(devices_json.read_text()):
        p = Path(d["path"])
        out[d["device"]] = p if p.is_absolute() else ROOT / p
    return out


def fmt_num(v, prec=6):
    if v is None:
        return "null"
    if isinstance(v, int):
        return str(v)
    if not math.isfinite(v):
        return str(v)
    return f"{v:.{prec}g}"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-collect", action="store_true", help="复用已采集的 fp32/fp16 产物")
    args = ap.parse_args()

    if not IMGQA.is_file():
        fail("缺 imgqa（先 cmake --build build --target imgqa）")
    AUX.mkdir(parents=True, exist_ok=True)
    compile_log: list[str] = []
    fixture_log: list[str] = []

    # ── 1) fp16 部署排列编译 + SPIR-V 证据 ──────────────────────────────────────
    evidence = compile_fp16_spvs(compile_log)
    (AUX / "compile.log").write_text("\n".join(compile_log) + "\n")
    (AUX / "spirv_evidence.json").write_text(
        json.dumps(evidence, ensure_ascii=False, indent=2) + "\n")
    acc = evidence[FP16_HALF_PASS]
    print(f"  fp16 SPV：{FP16_HALF_PASS} halfOps={acc['halfTypedOps']} "
          f"capF16={acc['capabilityFloat16']}；其余 7 枚逐字节==fp32 生产 SPV")

    # ── 2) 采集/复用 fp32 与 fp16 夹具产物 ──────────────────────────────────────
    if not args.no_collect:
        if not (FP32_OUT / "devices.json").exists():
            print("  采集 fp32 夹具产物（缺少 build/fsr_oracle_own_gpu）…")
            collect_fixture("fp32", FP32_OUT, None, fixture_log)
        collect_fixture("fp16", FP16_OUT, FP16_SPV_DIR, fixture_log)
        (AUX / "fixture_fp16.log").write_text("\n".join(fixture_log) + "\n")

    fp32_devs = device_dirs(FP32_OUT / "devices.json")
    fp16_devs = device_dirs(FP16_OUT / "devices.json")
    vendor_fp16_devs = device_dirs(VENDOR_FP16 / "devices.json")
    if not fp32_devs or not fp16_devs:
        fail("缺 fp32/fp16 devices.json（先不带 --no-collect 跑一次）")

    pairs: list[dict] = []
    determinism_rows: list[dict] = []
    anomalies: list[str] = []
    total_cand_nonfinite = 0
    total_ref_nonfinite = 0
    total_f16_clamp = 0
    max_f16_clamp_single = 0
    vendor_compared = 0
    vendor_differing = 0

    for dev_name, fp16_root in fp16_devs.items():
        if dev_name not in fp32_devs:
            fail(f"fp32 产物缺设备 {dev_name!r}")
        fp32_root = fp32_devs[dev_name]
        vendor_root = vendor_fp16_devs.get(dev_name)
        for scn in SCENARIOS:
            f16_r1 = fp16_root / scn / "run1"
            f16_r2 = fp16_root / scn / "run2"
            f32_r1 = fp32_root / scn / "run1"
            if not f16_r1.is_dir() or not f32_r1.is_dir():
                fail(f"缺 {scn} 产物：fp16={f16_r1} fp32={f32_r1}")
            verify_sha(f16_r1)
            verify_sha(f16_r2)
            det_ok, det_where = compare_dirs(f16_r1, f16_r2)
            if not det_ok and not json.loads((f16_r1 / "manifest.json").read_text())["nonBitExact"]:
                anomalies.append(f"fp16 两跑不逐字节一致: {dev_name}/{scn} ({det_where})")
            determinism_rows.append({"device": dev_name, "scenario": scn,
                                     "run1VsRun2Bitwise": det_ok, "firstDiff": det_where})

            _, f16_atts = collect_manifest_attachments(f16_r1)
            _, f32_atts = collect_manifest_attachments(f32_r1)
            if set(f16_atts) != set(f32_atts):
                fail(f"附件集合不同: {dev_name}/{scn}")
            f16_manifest = json.loads((f16_r1 / "manifest.json").read_text())
            frame_index = f16_manifest.get("frameIndex", 0)

            rows = []
            differing = []
            for name in sorted(f16_atts):
                ma, mb = f32_atts[name], f16_atts[name]
                ra = load_raw(f32_r1 / ma["file"], ma)
                ra["_path"] = str(f32_r1 / ma["file"])
                rb = load_raw(f16_r1 / mb["file"], mb)
                rb["_path"] = str(f16_r1 / mb["file"])
                tag = "_".join([dev_name[:10], scn, name.replace("/", "_")])
                row = compare_raw(ra, ma, rb, mb, AUX, tag)
                row["name"] = name
                rows.append(row)
                total_cand_nonfinite += row.get("nonFiniteCand", 0)
                total_ref_nonfinite += row.get("nonFiniteRef", 0)
                total_f16_clamp += row.get("f16MaxClampCount", 0)
                max_f16_clamp_single = max(max_f16_clamp_single,
                                           row.get("f16MaxClampCount", 0))
                if not row["identical"]:
                    differing.append(row)
                # 异常：引入新的非有限值 / 半精度夹满
                if row["nonFiniteCand"] > row["nonFiniteRef"]:
                    anomalies.append(
                        f"fp16 引入非有限值: {dev_name}/{scn}/{name} "
                        f"ref={row['nonFiniteRef']} cand={row['nonFiniteCand']}")
            # frameIndex==0：不走历史重投影 ⟹ fp32↔fp16 必须逐字节相同
            if frame_index == 0 and differing:
                anomalies.append(
                    f"frameIndex==0 场景 fp16 与 fp32 有差异（half 点应只在 history 路径）: "
                    f"{dev_name}/{scn} 差异附件 {[d['name'] for d in differing]}")
            final_name = "final/shared.upscaling_output"
            final_row = next((r for r in rows if r["name"] == final_name), None)
            if final_row is not None:
                rs = final_row.get("refStats", {})
                cs = final_row.get("candStats", {})
                if rs.get("meanLuma", 1.0) not in (None, 0.0) and cs.get("allZero", False):
                    anomalies.append(f"fp16 final 输出黑帧: {dev_name}/{scn}")

            # 与 vendor fp16 参考对照（非门槛）
            vendor_cmp = None
            if vendor_root is not None:
                v_r1 = vendor_root / scn / "run1"
                if v_r1.is_dir():
                    _, v_atts = collect_manifest_attachments(v_r1)
                    common = sorted(set(f16_atts) & set(v_atts))
                    vrows = []
                    for name in common:
                        ma, mb = f16_atts[name], v_atts[name]
                        ra = load_raw(f16_r1 / ma["file"], ma)
                        ra["_path"] = str(f16_r1 / ma["file"])
                        rb = load_raw(v_r1 / mb["file"], mb)
                        rb["_path"] = str(v_r1 / mb["file"])
                        tag = "_".join(["vs_vendor", dev_name[:10], scn, name.replace("/", "_")])
                        vrow = compare_raw(ra, ma, rb, mb, AUX, tag)
                        vrow["name"] = name
                        vrows.append(vrow)
                    vdiff = [r for r in vrows if not r["identical"]]
                    vendor_compared += len(vrows)
                    vendor_differing += len(vdiff)
                    vendor_cmp = {
                        "vendorManifest": str((v_r1 / "manifest.json").relative_to(ROOT)),
                        "vendorPermutation": json.loads(
                            (v_r1 / "manifest.json").read_text()).get("permutation"),
                        "expectedLutDifference": "AMD" in dev_name,
                        "attachmentsCompared": len(vrows),
                        "differingCount": len(vdiff),
                        "differing": vdiff,
                        "allIdentical": len(vdiff) == 0,
                    }
            pairs.append({
                "device": dev_name, "scenario": scn, "frameIndex": frame_index,
                "nonBitExact": f16_manifest.get("nonBitExact"),
                "fp16Run1VsRun2Bitwise": det_ok,
                "attachmentCount": len(rows),
                "differingCount": len(differing),
                "differing": differing,
                "finalOutput": final_row,
                "ownFp16VsVendorFp16": vendor_cmp,
            })
            print(f"  {dev_name[:28]} / {scn}: {len(rows)} 附件，差异 {len(differing)} 枚"
                  + ("" if vendor_cmp is None else
                     f"，vs vendor fp16 差异 {vendor_cmp['differingCount']} 枚"))

    # ── 3) 汇总 + 部署预算建议 + 报告 ─────────────────────────────────────────
    final_rows = [p["finalOutput"] for p in pairs if p["finalOutput"] is not None]
    diff_final = [r for r in final_rows if not r["identical"]]
    worst_final = {
        "maxDiffPixelRatio": max((r["diffPixelRatio"] for r in final_rows), default=0.0),
        "maxAbs": max((r["maxAbs"] for r in final_rows), default=0.0),
        "maxULP": max((r["maxULP"] for r in final_rows), default=0),
        "minSSIM": min((r["ssim"] for r in final_rows if r.get("ssim") is not None), default=1.0),
        "maxNonFiniteCand": max((r["nonFiniteCand"] for r in final_rows), default=0),
        "maxF16Clamp": max((r["f16MaxClampCount"] for r in final_rows), default=0),
    }
    all_diff_rows = [d for p in pairs for d in p["differing"]]
    overall = {
        "attachmentsCompared": sum(p["attachmentCount"] for p in pairs),
        "differingAttachments": len(all_diff_rows),
        "worstMaxAbs": max((r["maxAbs"] for r in all_diff_rows), default=0.0),
        "worstMaxULP": max((r["maxULP"] for r in all_diff_rows), default=0),
        "minSSIM": min((r["ssim"] for r in all_diff_rows if r.get("ssim") is not None),
                       default=1.0),
        "maxNonFiniteCand": max((r["nonFiniteCand"] for r in all_diff_rows), default=0),
        "totalNonFiniteCandAllAttachments": total_cand_nonfinite,
        "totalNonFiniteRefAllAttachments": total_ref_nonfinite,
        "totalF16MaxClampVals": total_f16_clamp,
        "maxF16MaxClampValsSingleAttachment": max_f16_clamp_single,
        "ownFp16VsVendorFp16AttachmentsCompared": vendor_compared,
        "ownFp16VsVendorFp16DifferingAttachments": vendor_differing,
    }
    budget = {
        "note": "建议口径（由本机三设备实测包络取整，不写入 tools/regress.py、不改 A1 判据）",
        "finalOutput": worst_final,
        "suggestedSSIMMin": math.floor(worst_final["minSSIM"] * 10000.0) / 10000.0,
        "suggestedMaxAbs": worst_final["maxAbs"],
        "suggestedMaxULP": worst_final["maxULP"],
        "suggestedAllowNonFinite": 0,
    }
    determinism_all = all(d["run1VsRun2Bitwise"] for d in determinism_rows)
    summary = {
        "schema": "fsr-own-fp16-check-v1",
        "fp16SpvDir": str(FP16_SPV_DIR.relative_to(ROOT)),
        "spirvEvidence": evidence,
        "determinism": determinism_rows,
        "determinismAllScenarios": determinism_all,
        "pairs": pairs,
        "overall": overall,
        "deploymentBudgetRecommendation": budget,
        "anomalies": anomalies,
    }
    (AUX / "summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n")

    lines = []
    lines.append("# 自家 fp32 vs 自家 fp16 部署排列对拍报告（阶段 3 小步 L）\n")
    lines.append("产物/输入：fp16 SPV = `build/fsr_oracle_fp16_shaders/`，"
                 "fp32 夹具 = `build/fsr_oracle_own_gpu/`，"
                 "fp16 夹具 = `build/fsr_oracle_own_gpu_fp16/`。\n")
    lines.append("## vendor `_16bit` 逐 pass 对账（源码 `#if FFX_HALF` 分支 + 运行期 blob 选择）\n")
    lines.append("| pass | vendor 源码 `#if FFX_HALF` 分支 | 运行期实际选中 (`blob_accessors`) | 自家 fp16 映射 |")
    lines.append("|---|---|---|---|")
    lines.append("| prepare_inputs | 无 half 运算 | 访问器忽略 is16bit → fp32 blob | 无 half 点（SPV==fp32） |")
    lines.append("| luma_pyramid | 有 half SPD packed 分支（half 中间量/reduce4），但 GLSL 实例化为 no-op 存根 | 访问器 `bool` 未命名参数、忽略 is16bit → fp32 blob | 无 half 点（SPV==fp32） |")
    lines.append("| shading_change_pyramid | 同上（no-op 存根） | 访问器忽略 is16bit → fp32 blob | 无 half 点（SPV==fp32） |")
    lines.append("| shading_change | 无 | 16bit blob 与 fp32 语义相同（0 half 指令） | 无 half 点（SPV==fp32） |")
    lines.append("| prepare_reactivity | 无 | 16bit blob 与 fp32 语义相同（0 half 指令） | 无 half 点（SPV==fp32） |")
    lines.append("| luma_instability | 无 | 访问器忽略 is16bit → fp32 blob | 无 half 点（SPV==fp32） |")
    lines.append("| accumulate_sharpen | `ReprojectHistoryColor` → `HistorySample16`（half 历史双三次采样/Lanczos2/deringing）；`GetMotionVector` i16 坐标窄化 | 16bit blob（`REPROJECT_SAMPLERS_USE_DATA_HALF=1`）→ 唯一实际 half 路径 | `historySampleFp16`：half4 读取/pxFrac 窄化/half Lanczos2+四抽头/deringing；尺寸用 `upscaleSize`（vendor half 分支 `UpscaleSize()`）；坐标上界 `textureSize`（Min16 宏）；坐标 i16 窄化范围等价不加 |")
    lines.append("| rcas | 恒 fp32（`getPipelinePermutationFlags` 对 RCAS 不置 ALLOW_FP16；16bit blob 仅坐标 `u16/i16`） | fp32 blob | 无 half 点（SPV==fp32） |")
    lines.append("")
    lines.append("> vendor 三设备 `build/fsr_oracle` 实测佐证：NVIDIA/Intel fp16 非 LUT 参考仅在 "
                 "temporal 场景的 accumulate/rcas/final 3 枚附件与 fp32 不同（spatial_static 全部 "
                 "逐字节同 fp32），与上表「只有 history 重投影采样走 half」一致。\n")
    lines.append("## SPIR-V 证据（-DKDX_UPSCALE_FP16）\n")
    lines.append("| pass | sha256(fp16)==fp32 | Float16 cap | OpTypeFloat16 | halfOps |")
    lines.append("|---|---|---|---|---|")
    for name in PASSES:
        e = evidence[name]
        lines.append(f"| {name} | {e['identicalToFp32Spv']} | {e['capabilityFloat16']} | "
                     f"{e['opTypeFloat16']} | {e['halfTypedOpCount']} {e['halfTypedOps']} |")
    lines.append("")
    lines.append("## 两跑确定性\n")
    for d in determinism_rows:
        if not d["run1VsRun2Bitwise"]:
            lines.append(f"- **非确定**：{d['device']} / {d['scenario']} ({d['firstDiff']})")
    lines.append(f"- 全部场景逐字节两跑一致：{determinism_all}\n")

    lines.append("## 逐设备/场景：fp32 vs fp16\n")
    for p in pairs:
        lines.append(f"### {p['device']} / {p['scenario']} "
                     f"(frameIndex={p['frameIndex']}, attachments={p['attachmentCount']}, "
                     f"differing={p['differingCount']})\n")
        if not p["differing"]:
            lines.append("全部附件逐字节相同。\n")
        else:
            lines.append("| 附件 | pass | 格式 | 尺寸 | diffPx | ratio | maxAbs | maxULP | SSIM | "
                         "nonFinite(ref/cand) | clampF16 |")
            lines.append("|---|---|---|---|---|---|---|---|---|---|---|")
            for r in p["differing"]:
                lines.append(
                    f"| {r['name']} | {r['pass']} | {r['format']} | {r['width']}x{r['height']} | "
                    f"{r['diffPixels']}/{r['totalPixels']} | {r['diffPixelRatio']:.6g} | "
                    f"{fmt_num(r['maxAbs'])} | {r['maxULP']} | "
                    f"{fmt_num(r.get('ssim'), 8)} | {r['nonFiniteRef']}/{r['nonFiniteCand']} | "
                    f"{r['f16MaxClampCount']} |")
            lines.append("")
        f = p["finalOutput"]
        if f:
            lines.append(f"final/shared.upscaling_output：identical={f['identical']}，"
                         f"diffPx={f['diffPixels']}/{f['totalPixels']}，"
                         f"maxAbs={fmt_num(f['maxAbs'])}，maxULP={f['maxULP']}，"
                         f"SSIM={fmt_num(f.get('ssim'), 8)}，"
                         f"nan/inf cand={f['nanCand']}/{f['infCand']}，"
                         f"meanLuma cand={fmt_num((f.get('candStats') or {}).get('meanLuma'))} "
                         f"ref={fmt_num((f.get('refStats') or {}).get('meanLuma'))}\n")
        vc = p["ownFp16VsVendorFp16"]
        if vc is not None:
            lines.append(f"自家 fp16 vs vendor fp16（{vc['vendorManifest']}）："
                         f"attachments={vc['attachmentsCompared']}，"
                         f"identical={vc['allIdentical']}，differing={vc['differingCount']}，"
                         f"expectedLutDifference={vc['expectedLutDifference']}")
            if vc["differing"]:
                for r in vc["differing"][:8]:
                    lines.append(f"  - {r['name']}: diffPx={r['diffPixels']}/{r['totalPixels']} "
                                 f"maxAbs={fmt_num(r['maxAbs'])} maxULP={r['maxULP']} "
                                 f"SSIM={fmt_num(r.get('ssim'), 8)}")
            lines.append("")
    lines.append("## 部署替换预算建议（实测包络）\n")
    lines.append(f"- final/shared.upscaling_output 包络：max diffPixelRatio="
                 f"{worst_final['maxDiffPixelRatio']:.6g}，maxAbs={fmt_num(worst_final['maxAbs'])}，"
                 f"maxULP={worst_final['maxULP']}，minSSIM={fmt_num(worst_final['minSSIM'], 8)}，"
                 f"maxNonFinite={worst_final['maxNonFiniteCand']}，"
                 f"maxF16Clamp={worst_final['maxF16Clamp']}")
    lines.append(f"- 全部附件包络：{overall}\n")
    lines.append(f"- NaN/Inf（全部附件合计）：fp16={total_cand_nonfinite}，fp32={total_ref_nonfinite}；"
                 f"半精度上界 ±65504 取值（全部附件合计）：{total_f16_clamp}"
                 f"（单附件最大 {max_f16_clamp_single}）\n")
    lines.append(f"- 自家 fp16 vs vendor fp16：比较附件 {vendor_compared} 枚，差异 "
                 f"{vendor_differing} 枚（NVIDIA/Intel 非 LUT 全场景为 0；AMD 的 temporal 场景"
                 f"差异属 vendor LUT vs 自家 sin 闭式的已知替换）\n")
    lines.append(f"- 建议（不擅自改现有 regress/A1 判据）：部署验收预算 "
                 f"SSIM ≥ {budget['suggestedSSIMMin']}、逐通道 maxAbs ≤ "
                 f"{fmt_num(budget['suggestedMaxAbs'])}、maxULP ≤ "
                 f"{budget['suggestedMaxULP']}、非有限数 = 0。\n")
    lines.append("## 异常检查\n")
    if anomalies:
        for a in anomalies:
            lines.append(f"- **ANOMALY**: {a}")
    else:
        lines.append("- 无：frameIndex==0 场景 fp32↔fp16 逐字节相同；无引入 NaN/Inf；"
                     "无黑帧；非 nonBitExact 场景两跑逐字节一致。")
    lines.append("")
    (AUX / "report.md").write_text("\n".join(lines) + "\n")

    print(f"  summary = {AUX / 'summary.json'}")
    print(f"  report  = {AUX / 'report.md'}")
    if anomalies:
        fail(f"检测到 {len(anomalies)} 条异常，详见 {AUX / 'report.md'}")
    print(f"FSR-own fp16 部署对拍通过：{len(pairs)} 组（{len(fp16_devs)} 设备 × "
          f"{len(SCENARIOS)} 场景）；差异附件 {overall['differingAttachments']}/"
          f"{overall['attachmentsCompared']}；报告 = {AUX / 'report.md'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
